// File: ProtoLink.cpp
// Description: Link A binary protocol (port 8439), built on
//              _rmk_Shared's generated codec (protocol_opcodes.h) + Frame.h. Replaces
//              _FuZzAPP_Diffuser.ino's PROTO namespace (ASCII "Ds"/"Dn"/"#SS..." scheme)
//              - see _rmk_Shared/01_PROTOCOL.md for the wire format this now speaks.
// Author: FuzzBC
// Date: 2026-08-27
#include "ProtoLink.h"                                                   // this module's own declarations
#include "Globals.h"                                                     // extern global mode/strip/usage/parfum/protocol state
#include "Log.h"                                                         // LOG::logMsg()/vlogMsg macro
#include "ModeButton.h"                                                  // MODE::cmdDiffuserOn()/cmdModeTarget()/modeName()
#include "Strip.h"                                                       // STRIP::stripStatusCode()/effectName()
#include "Usage.h"                                                       // USAGE::averageRefillCycleSec()/finalizeRefillCycle()/removeHistoryEntryAt()
#include "Parfum.h"                                                      // PARFUM::parfumStart()/parfumStop()/parfumRemainingMin()
#include "Diag.h"                                                        // DIAG::health()/parfumTrace()
#include "Wifi.h"                                                        // (transitively used by other modules included above)
#include "../_rmk_Diffuser_DEF.h"                                        // compile-time constants (UDP_PORT, MODE_MAX, PARFUM_MAX_MIN, ...)
#include <Frame.h>   // angle-bracket - see Globals.h's comment on why

namespace PROTOLINK {                                                 // binary UDP protocol module

using namespace Proto;                                                   // bring Opcode/Flag/AckResult/etc. into scope unqualified

// -- outbound plumbing -------------------------------------------------

/** Send one frame to the cached sender IP:UDP_PORT. Single attempt, no
    spin-retry - mirrors the original PROTO::udpSend()'s reasoning: a retry
    loop could busy-wait loop() long enough to miss or miscount a real
    buzzer confirmation beep. A dropped reply is picked up by the next poll. */
/**
 * Builds and sends one Link A UDP frame to the cached sender IP:UDP_PORT.
 * Single attempt, no retry.
 *
 * @param opcode Opcode to send.
 * @param seq Frame sequence number (0 for unsolicited telemetry).
 * @param flags Frame flag bits (e.g. IS_ACK, IS_TELEMETRY).
 * @param payload Raw payload bytes for this frame (may be null if `payloadLen` is 0).
 * @param payloadLen Payload length in bytes.
 * @returns void: silently does nothing if WiFi is down, no sender is cached, or the build/send fails.
 */
static void sendFrame(Opcode opcode, uint8_t seq, uint8_t flags,      // builds and sends one Link A UDP frame to the cached sender IP:UDP_PORT. Single attempt, no retry
                       const uint8_t *payload, size_t payloadLen) {
    if (WiFi.status() != WL_CONNECTED) return;                        // no point building a frame with no link to send it over
    if (g_udpSenderIP == IPAddress(0, 0, 0, 0)) return;              // no known sender yet - nowhere to send this frame

    uint8_t frame[FRAME_MAX_BYTES];                                    // stack buffer for the built frame
    size_t n = BuildFrame(opcode, seq, flags, payload, payloadLen, frame, sizeof(frame)); // encode the frame into the buffer
    if (n == 0) return;                                                 // encoding failed (e.g. payload too large) - nothing to send
    if (!g_udp.beginPacket(g_udpSenderIP, UDP_PORT)) return;         // couldn't start the outgoing packet - give up on this send
    g_udp.write(frame, n);                                             // write the encoded frame bytes
    g_udp.endPacket();                                                  // send the packet
}

/**
 * Sends a frame flagged as unsolicited telemetry (sequence 0).
 *
 * @param opcode Opcode to send.
 * @param payload Raw payload bytes for this frame.
 * @param payloadLen Payload length in bytes.
 * @returns void.
 */
static void sendTelemetry(Opcode opcode, const uint8_t *payload, size_t payloadLen) { // sends a frame flagged as unsolicited telemetry (sequence 0)
    sendFrame(opcode, 0, (uint8_t)Flag::IS_TELEMETRY, payload, payloadLen); // telemetry frames always use sequence 0 and the IS_TELEMETRY flag
}

/**
 * Sends an ACK frame carrying a result code, matching an inbound request's sequence number.
 *
 * @param seq Sequence number of the frame being acknowledged.
 * @param result AckResult code to report.
 * @returns void.
 */
static void sendAck(uint8_t seq, uint8_t result) {                    // sends an ACK frame carrying a result code, matching an inbound request's sequence number
    uint8_t payload[1] = { result };                                   // ACK payload is a single result-code byte
    sendFrame(Opcode::ACK, seq, (uint8_t)Flag::IS_ACK, payload, 1);  // send the ACK, echoing the requester's own sequence number
}

/**
 * Sends a LOG (0x03) telemetry frame carrying a level and text message.
 *
 * @param level Log level byte.
 * @param text Null-terminated message text (truncated if too long to fit one frame).
 * @returns void.
 */
void sendLog(uint8_t level, const char *text) {                       // sends a LOG (0x03) telemetry frame carrying a level and text message
    size_t textLen = strlen(text);                                     // length of the message text to send
    if (textLen > FRAME_MAX_BYTES - FRAME_OVERHEAD_BYTES - 2) textLen = FRAME_MAX_BYTES - FRAME_OVERHEAD_BYTES - 2; // truncate to fit within one frame
    uint8_t payload[FRAME_MAX_BYTES];                                  // stack buffer for the LOG payload
    payload[0] = level;                                                  // first byte: log level
    payload[1] = 0;  // source - no per-module taxonomy on this board yet, see Diag.cpp
    memcpy(payload + 2, text, textLen);                               // copy the (possibly truncated) message text after the header bytes
    sendTelemetry(Opcode::LOG, payload, 2 + textLen);                // send as a LOG telemetry frame
}

/** DIFFUSER_STATUS_QUERY reply - mirrors the original "Ds"/"Dc" reply
    exactly field for field, now as a binary TELEM_DIFFUSER_STATUS frame. */
/**
 * Builds and sends a DIFFUSER_STATUS_QUERY reply as a TELEM_DIFFUSER_STATUS
 * telemetry frame, and optionally logs a human-readable summary of it.
 *
 * @param silent True to suppress the Serial/Telnet log line (still sends the telemetry frame either way).
 * @returns void.
 */
void cmdStatusQuery(bool silent) {                                    // builds and sends a DIFFUSER_STATUS_QUERY reply as a TELEM_DIFFUSER_STATUS telemetry frame, and optionally logs a human-readable summary of it
    TelemDiffuserStatusPayload s{};                                    // status reply payload, built field by field
    s.mode             = g_outOfWater ? STATUS_MODE_OUT_OF_WATER : g_mode; // synthetic out-of-water mode value, or the real mode otherwise
    s.strip             = STRIP::stripStatusCode();                   // encoded current strip mode/effect
    s.parfum_min        = PARFUM::parfumRemainingMin();               // minutes remaining in an active parfum window (0 if none)
    s.usage_min         = (uint16_t)min((uint32_t)(g_usageAccumSec / 60UL), (uint32_t)0xFFFF); // accumulated usage time, in minutes, clamped to 16 bits
    s.avg_min           = (uint16_t)min((uint32_t)(USAGE::averageRefillCycleSec() / 60UL), (uint32_t)0xFFFF); // average refill cycle length, in minutes, clamped to 16 bits
    s.refill_count      = g_refillHistoryCount;                        // number of history entries currently recorded
    s.lifetime_refills  = (uint16_t)min(g_totalRefillCount, (uint32_t)0xFFFF); // lifetime refill count, clamped to 16 bits
    s.forced_shutdown   = g_forceShutdown ? 1 : 0;                     // whether the force-shutdown lock is currently engaged

    uint8_t buf[TELEM_DIFFUSER_STATUS_SIZE];                          // stack buffer for the packed payload
    size_t n = Pack(s, buf);                                            // pack the struct into wire-format bytes
    sendTelemetry(Opcode::TELEM_DIFFUSER_STATUS, buf, n);            // send the status reply as telemetry

    if (silent) return;                                                 // caller requested no log line - the frame was still sent above
    vlogMsg("UDP_S", "status reply sent (mode=%s%s%s strip=%u(%s) dual=%s br=%u/255 speed=%ums usage=%umin avg=%umin refills=%u/%u total=%u)", // verbose-log a human-readable summary
              MODE::modeName(g_mode),
              g_outOfWater ? " [OUT OF WATER]" : "",
              g_parfumActive ? " [PARFUM]" : "",
              s.strip, STRIP::stripStatusName(s.strip),
              g_effectDual ? "yes" : "no", g_stripBrightness, g_effectTickMs,
              s.usage_min, s.avg_min, g_refillHistoryCount, REFILL_HISTORY_SIZE, s.lifetime_refills);
}

/** DIFFUSER_HISTORY_QUERY reply - count + up to 10x minutes, oldest-first,
    unused trailing slots zero. Same "raw" hand-codec as the original ASCII
    "Dh" reply (see protocol_table.json's note on this opcode). */
/**
 * Builds and sends a DIFFUSER_HISTORY_QUERY reply as a
 * TELEM_DIFFUSER_HISTORY telemetry frame: a count byte followed by up to
 * REFILL_HISTORY_SIZE 16-bit minute values, oldest-first, unused trailing
 * slots zeroed.
 *
 * @returns void.
 */
static void cmdHistoryQuery() {                                       // builds and sends a DIFFUSER_HISTORY_QUERY reply as a TELEM_DIFFUSER_HISTORY telemetry frame
    uint8_t payload[1 + REFILL_HISTORY_SIZE * 2];                    // count byte + 2 bytes per history slot
    payload[0] = g_refillHistoryCount;                                // first byte: number of valid entries
    for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) {              // every history slot, oldest-first logical order
        uint32_t minutes = 0;                                          // default to zero for unused trailing slots
        if (i < g_refillHistoryCount) {                               // this slot holds a valid entry
            uint8_t idx = (g_refillHistoryCount < REFILL_HISTORY_SIZE) // buffer not yet full - logical order matches physical order
                        ? i
                        : (uint8_t)((g_refillHistoryNext + i) % REFILL_HISTORY_SIZE); // buffer full - oldest entry is right after the write cursor
            minutes = g_refillHistory[idx] / 60UL;                   // convert this entry's duration from seconds to minutes
        }
        uint16_t m = (uint16_t)min(minutes, (uint32_t)0xFFFF);      // clamp to 16 bits for the wire format
        payload[1 + i * 2]     = (uint8_t)(m >> 8);                 // high byte of this entry's minute value
        payload[1 + i * 2 + 1] = (uint8_t)(m & 0xFF);               // low byte of this entry's minute value
    }
    sendTelemetry(Opcode::TELEM_DIFFUSER_HISTORY, payload, sizeof(payload)); // send the history reply as telemetry
    vlogMsg("UDP_S", "history reply sent (%u/%u entries)", g_refillHistoryCount, REFILL_HISTORY_SIZE); // verbose-log the reply
}

// -- inbound dispatch ---------------------------------------------------

/**
 * Parses and applies a DIFFUSER_TURN_ON payload: validates its fields, then
 * either applies it immediately, queues it behind an active parfum window,
 * or rejects it.
 *
 * @param payload Raw payload bytes for the DIFFUSER_TURN_ON opcode.
 * @param len Payload length in bytes.
 * @returns void: sets g_ackResult on rejection/queuing, leaves it unset (OK) on a successful immediate apply.
 */
static void handleTurnOn(const uint8_t *payload, size_t len) {        // parses and applies a DIFFUSER_TURN_ON payload
    if (g_forceShutdown) { LOG::logMsg("UDP_R", "turn-on request blocked - force-shutdown lock is engaged"); g_ackResult = AckResult::BLOCKED; return; } // locked - refuse to turn on until an explicit shutdown clears it
    if (len < 8) { LOG::logMsg("UDP_R", "turn-on request rejected - payload too short"); g_ackResult = AckResult::REJECTED; return; } // minimum single-colour payload size not met
    uint8_t mode = payload[0];                                          // requested target mode
    bool    dual = payload[1] != 0;                                     // whether this is a dual-colour payload
    size_t  need = dual ? 11 : 8;                                       // minimum payload size for this variant
    if (len < need) { LOG::logMsg("UDP_R", "turn-on request rejected - payload too short for dual=%s", dual ? "yes" : "no"); g_ackResult = AckResult::REJECTED; return; } // dual payload didn't include the second colour's bytes

    DnPayload p{};                                                       // decoded strip payload, built field by field
    p.dual = dual;                                                       // carry the dual-colour flag through
    p.r1 = payload[2]; p.g1 = payload[3]; p.b1 = payload[4];          // primary colour, always present
    size_t off = 5;                                                       // offset of the fields after the colour(s)
    if (dual) { p.r2 = payload[5]; p.g2 = payload[6]; p.b2 = payload[7]; off = 8; } // secondary colour, only present for dual payloads
    p.brightness = payload[off];                                        // brightness byte, right after the colour(s)
    p.effect     = payload[off + 1];                                    // effect index byte
    p.speedMs    = payload[off + 2];                                    // animation speed byte

    if (p.effect > STRIP_EFFECT_COUNT) { LOG::logMsg("UDP_R", "turn-on request rejected - effect %u out of range", p.effect); g_ackResult = AckResult::REJECTED; return; } // effect index out of the valid 0..STRIP_EFFECT_COUNT range
    if (mode == 0 || mode > MODE_MAX) { LOG::logMsg("UDP_R", "turn-on request rejected - mode %u is invalid (must be 1-%u)", mode, MODE_MAX); g_ackResult = AckResult::REJECTED; return; } // mode out of the valid 1..MODE_MAX range

    if (g_parfumActive) {                                                // a parfum window is currently running - queue this request instead of applying it now
        g_parfumPendingKind    = PARFUM_PEND_ON;                       // record that a turn-on is queued
        g_parfumPendingMode    = mode;                                  // remember the queued target mode
        g_parfumPendingPayload = p;                                     // remember the queued strip payload
        LOG::logMsg("PARFUM", "queued mode change: %s - %u min remaining", MODE::modeName(mode), PARFUM::parfumRemainingMin()); // announce the queuing
        g_ackResult = AckResult::LOCKED;                                // report that the request was accepted but deferred (locked by parfum)
        return;                                                           // nothing more to do until the parfum window resolves
    }

    LOG::logMsg("UDP_R", "turn-on request: mode %s, effect %s, brightness %u/255", MODE::modeName(mode), STRIP::effectName(p.effect), p.brightness); // announce the request being applied
    if (!MODE::cmdDiffuserOn(mode, p)) g_ackResult = AckResult::LOCKED; // apply it; if rejected for some other reason, report locked
}

/**
 * Applies an actual shutdown: queues behind an active parfum window (same
 * as any other command arriving mid-window), otherwise requests mode 0
 * immediately. Shared by the DIFFUSER_SHUTDOWN and DIFFUSER_FORCE_SHUTDOWN
 * dispatch cases - both end up turning the diffuser off the same way, they
 * only differ in whether g_forceShutdown gets set beforehand.
 *
 * @returns void: sets g_ackResult as appropriate (LOCKED if queued/rejected).
 */
static void applyShutdown() {                                         // applies an actual shutdown
    if (g_parfumActive) {                                                // a parfum window is running - queue the shutdown instead of applying it now
        g_parfumPendingKind = PARFUM_PEND_OFF;                         // record that a turn-off is queued
        LOG::logMsg("PARFUM", "turn-off queued - %u min remaining", PARFUM::parfumRemainingMin()); // announce the queuing
        cmdStatusQuery();                                                // send a status reply reflecting the still-active parfum window
        g_ackResult = AckResult::LOCKED;                               // report that the request was accepted but deferred (locked by parfum)
        return;                                                           // nothing more to do until the parfum window resolves
    }
    MODE::armStatusReply(UDP_STATUS_AFTER_SHUTDOWN);                  // arrange to reply once the shutdown completes
    if (!MODE::cmdModeTarget(0)) { MODE::clearPendingStatusReply(); g_ackResult = AckResult::LOCKED; } // request rejected - cancel the deferred reply and report locked
}

/**
 * Routes one decoded inbound opcode to its handler, mutating g_ackResult
 * for the caller's subsequent ACK (if requested).
 *
 * @param opcode The received frame's opcode byte.
 * @param payload Raw payload bytes for this opcode.
 * @param len Payload length in bytes.
 * @returns void.
 */
static void dispatch(uint8_t opcode, const uint8_t *payload, size_t len) { // routes one decoded inbound opcode to its handler, mutating g_ackResult for the caller's subsequent ACK (if requested)
    switch ((Opcode)opcode) {                                            // dispatch on the decoded opcode
        case Opcode::KEEPALIVE:                                       // only proves the link is alive
            break;  // liveness only, no state change

        case Opcode::HELLO:                                           // only announces the peer
            break;  // v1 both ends, nothing to negotiate yet - ACK_OK below

        case Opcode::DIAG_HEALTH:                                     // full report requested
            DIAG::health();                                              // send the one-shot subsystem health summary
            break;                                                    // handled

        case Opcode::DIAG_PARFUM_TRACE:                               // parfum trace requested
            DIAG::parfumTrace();                                        // send the detailed parfum state trace
            break;                                                    // handled

        case Opcode::DIFFUSER_STATUS_QUERY: {                          // request for a status reply, optionally silent
            DiffuserStatusQueryPayload q{};                             // decoded query payload
            bool verbose = Unpack(payload, len, q) ? (q.verbose != 0) : true; // default to verbose if the payload didn't decode
            cmdStatusQuery(!verbose);                                    // send the reply, logging unless the caller asked for silence
            break;                                                    // handled
        }

        case Opcode::DIFFUSER_HISTORY_QUERY:                          // usage history requested
            cmdHistoryQuery();                                          // send the refill-history reply
            break;                                                    // handled

        case Opcode::DIFFUSER_HISTORY_REMOVE: {                        // request to delete one history entry
            DiffuserHistoryRemovePayload q{};                          // decoded removal-request payload
            if (!Unpack(payload, len, q) || !USAGE::removeHistoryEntryAt(q.index)) { // decode failed, or the index was out of range
                LOG::logMsg("UDP_R", "history entry-remove rejected - index out of range"); // announce the rejection
                g_ackResult = AckResult::REJECTED;                     // report the rejection
                break;                                                    // nothing more to do
            }
            cmdStatusQuery();                                            // successful removal - send an updated status reply
            break;                                                    // handled
        }

        case Opcode::DIFFUSER_MANUAL_REFILL:                          // the tank was refilled by hand
            LOG::logMsg("USAGE", "manual refill - banking %lus, resetting accumulator", g_usageAccumSec); // announce the manual refill
            if (g_oowAlertActive) { g_oowAlertActive = false; LOG::logMsg("WATER", "out-of-water alert cleared (manual refill)"); } // a manual refill implies the water issue is resolved
            g_outOfWater = false;                                       // clear the out-of-water flag along with the alert
            USAGE::finalizeRefillCycle();                              // bank the current usage accumulator as a finalized cycle
            cmdStatusQuery();                                            // send an updated status reply
            break;                                                    // handled

        case Opcode::DIFFUSER_SHUTDOWN:                               // switch off
            // A plain (non-forcing) shutdown always clears the force-shutdown
            // lock too, whoever sent it - SmartTV_R4's own auto-off, this
            // app, or anything else. That's the only way the lock resets
            // (see DIFFUSER_FORCE_SHUTDOWN below), matching the "if received
            // mode off, reset that force shutdown status" spec.
            g_forceShutdown = false;                                    // clear the lock - an explicit "off" resets it
            LOG::logMsg("UDP_R", "shutdown request - turning off");  // announce the immediate shutdown request
            applyShutdown();                                             // queue behind an active parfum window, or apply immediately
            break;                                                    // handled

        case Opcode::DIFFUSER_FORCE_SHUTDOWN:                         // switch off and stay off
            // The app's "shut down for this session" option: engage the
            // lock, then turn off exactly like a plain DIFFUSER_SHUTDOWN.
            LOG::logMsg("UDP_R", "force-shutdown request - turning off and locking"); // announce the lock engaging
            g_forceShutdown = true;                                     // engage the lock
            applyShutdown();                                             // queue behind an active parfum window, or apply immediately
            break;                                                    // handled

        case Opcode::DIFFUSER_TURN_ON:                                // switch on
            handleTurnOn(payload, len);                                // delegate to the dedicated turn-on handler
            break;                                                    // handled

        case Opcode::DIFFUSER_PARFUM_START: {                          // request to start a timed parfum window
            if (g_forceShutdown) { LOG::logMsg("UDP_R", "parfum start blocked - force-shutdown lock is engaged"); g_ackResult = AckResult::BLOCKED; break; } // locked - refuse to start until an explicit shutdown clears it
            DiffuserParfumStartPayload q{};                            // decoded parfum-start payload
            if (!Unpack(payload, len, q)) { g_ackResult = AckResult::REJECTED; break; } // decode failed - reject outright
            if (q.mode != 1 && q.mode != 2) {                          // only CONT (1) or 10 SEC (2) are valid parfum modes
                LOG::logMsg("UDP_R", "parfum start rejected - mode %u is invalid (must be 1=CONT or 2=10 SEC)", q.mode); // announce the rejection
                g_ackResult = AckResult::REJECTED;                     // report the rejection
                break;                                                    // nothing more to do
            }
            bool clamped = false;                                       // whether the requested duration had to be clamped
            if (q.minutes > PARFUM_MAX_MIN) {                          // requested duration exceeds the maximum
                LOG::logMsg("UDP_R", "parfum minutes clamped: %u min requested, max is %u min", q.minutes, PARFUM_MAX_MIN); // announce the clamp
                q.minutes = PARFUM_MAX_MIN;                             // clamp to the maximum
                clamped = true;                                          // remember that clamping occurred, for the ACK result below
            }
            if (q.minutes == 0) { g_ackResult = AckResult::REJECTED; break; }  // start opcode always needs minutes>0; use CANCEL for 0
            if (!PARFUM::parfumStart(q.minutes, q.mode)) g_ackResult = AckResult::LOCKED; // start rejected for some other reason - report locked
            else if (clamped) g_ackResult = AckResult::CLAMPED;       // started successfully, but the duration was clamped - report that
            break;                                                    // handled
        }

        case Opcode::DIFFUSER_PARFUM_CANCEL:                          // end the parfum window
            if (g_parfumActive) { if (!PARFUM::parfumStop("cancel command")) g_ackResult = AckResult::LOCKED; } // stop the active window; report locked if the stop itself was rejected
            else {                                                        // no parfum window is active to cancel
                LOG::logMsg("UDP_R", "parfum cancel rejected - already inactive"); // announce the rejection
                g_ackResult = AckResult::REJECTED;                     // report the rejection
                cmdStatusQuery();                                        // still send a status reply, for the caller's benefit
            }
            break;                                                    // handled

        default:                                                      // unknown command
            LOG::logMsg("UDP_R", "unrecognized opcode: 0x%02X", opcode); // announce the unknown opcode
            g_ackResult = AckResult::UNSUPPORTED;                     // report that this opcode isn't supported
            break;                                                    // handled
    }
}

// -- entry points ---------------------------------------------------------

// Idempotent - called from both WIFI::finishWifiConnect() (the moment WiFi
// connects during setup()'s own blocking wait) and unconditionally again
// right after in _rmk_Diffuser.ino's setup(), which is the only opener at
// all if that first connect attempt timed out instead. Guarding here (one
// state flag, checked in the one place both paths funnel through) means
// neither caller has to know about the other, instead of re-binding the
// same socket twice on every normal boot.
/**
 * Opens the Link A UDP socket, idempotently (safe to call more than once).
 *
 * @returns void.
 */
static const unsigned long UDP_IDLE_REBIND_MS = 300000UL;              // rebind the socket after 5 min with no received packet while WiFi is up

void udpOpen() {                                                      // opens the Link A UDP socket, idempotently (safe to call more than once)
    static bool opened = false;                                        // persists across calls - tracks whether the socket is already open
    if (opened) return;                                                 // already open - nothing more to do
    g_udp.begin(UDP_PORT);                                              // bind the UDP socket to the configured port
    opened = true;                                                       // remember that the socket is now open
    vlogMsg("UDP", "socket opened on port %d", UDP_PORT);             // verbose-log the socket open
}

/**
 * Force-rebinds the Link A UDP socket (stop + begin on the same port).
 *
 * @returns void.
 */
static void udpRebind() {                                             // force-rebinds the Link A UDP socket (stop + begin on the same port)
    g_udp.stop();                                                        // release the old socket
    g_udp.begin(UDP_PORT);                                              // bind a fresh one on the configured port
    LOG::logMsg("UDP", "socket rebound on port %d", UDP_PORT);        // announce the rebind
}

/**
 * Polls the UDP socket for one incoming packet, parses it as a Link A
 * frame, dispatches it, and sends an ACK if the sender requested one.
 * Also periodically re-checks WiFi connectivity before bothering to poll.
 *
 * @returns void.
 */
void tick() {                                                         // polls the UDP socket for one incoming packet, parses it as a Link A frame, dispatches it, and sends an ACK if the sender requested one
    static unsigned long chk    = 0;                                    // last time WiFi connectivity was re-checked
    static bool          ok     = false;                               // cached result of the last connectivity check
    static bool          wasOk  = true;                                // connectivity at the previous check, to detect a reconnect
    static unsigned long lastRx = 0;                                   // last time a UDP packet was received (or the socket was rebound)
    unsigned long now = millis();                                       // current time
    if (now - chk >= 500) { ok = (WiFi.status() == WL_CONNECTED); chk = now; } // re-check connectivity at most twice a second
    if (!ok) { wasOk = false; return; }                                 // no WiFi - nothing to poll
    if (!wasOk) {                                                        // WiFi just came back after a drop
        wasOk = true;                                                    // remember we're connected again
        udpRebind();                                                     // udpOpen() is idempotent and never refreshed the socket - rebind it now
        lastRx = now;                                                    // restart the idle watchdog
    }
    if (lastRx == 0) lastRx = now;                                      // first call - start the idle watchdog from now
    if (now - lastRx > UDP_IDLE_REBIND_MS) {                            // connected but no packet for a long time - socket may be silently dead
        udpRebind();                                                     // self-heal: rebind the socket
        lastRx = now;                                                    // restart the idle watchdog
    }

    int sz = g_udp.parsePacket();                                      // check for and start parsing any waiting packet
    if (sz <= 0) return;                                                 // nothing waiting
    if (sz >= UDP_BUF_SIZE) return;                                   // oversized packet - the next parsePacket() drops it (flush() would transmit on this core)

    lastRx = now;                                                        // a packet arrived - the socket is alive
    const IPAddress senderIP = g_udp.remoteIP();                      // sender of this packet, not trusted until the frame validates
    int len = g_udp.read((char*)g_udpRxBuf, UDP_BUF_SIZE - 1);       // read the packet into the receive buffer
    if (len <= 0) return;                                               // nothing actually read despite parsePacket() reporting a size

    ParsedFrame f = ParseFrame(g_udpRxBuf, (size_t)len);              // decode the buffer as a Link A frame
    if (!f.ok) {                                                          // the frame failed validation (bad magic, CRC, etc.)
        vlogMsg("UDP_R", "malformed frame (%d bytes) dropped", len); // verbose-log the drop
        return;                                                           // nothing more to do with an invalid frame
    }

    g_udpSenderIP = senderIP;                                         // valid frame - replies now go to this device
    vlogMsg("UDP_R", "recv opcode=0x%02X seq=%u len=%u", f.opcode, f.seq, (unsigned)f.payloadLen); // verbose-log the received frame
    g_ackResult = AckResult::OK;                                       // default ACK result before dispatch, overridden by handlers as needed
    dispatch(f.opcode, f.payload, f.payloadLen);                      // route the frame to its opcode handler

    if (f.flags & (uint8_t)Flag::ACK_REQ) sendAck(f.seq, (uint8_t)g_ackResult); // the sender requested an ACK - send one with the dispatch's result
}

#ifdef DIF_TEST_MODE                                                  // test build only
/**
 * Test-only entry point running a payload through the exact same dispatch()
 * the real UDP path uses, without an actual socket round-trip.
 *
 * @param opcode Opcode to dispatch.
 * @param payload Raw payload bytes for this opcode.
 * @param len Payload length in bytes.
 * @returns The AckResult the dispatch selected.
 */
Proto::AckResult dispatchForTest(uint8_t opcode, const uint8_t *payload, size_t len) { // test-only entry point running a payload through the exact same dispatch() the real UDP path uses, without an actual socket round-trip
    g_ackResult = AckResult::OK;                                       // default ACK result before dispatch, same as the real tick() path
    dispatch(opcode, payload, len);                                    // route through the identical dispatch logic a real frame would hit
    return g_ackResult;                                                 // hand back whatever result the dispatch selected
}
#endif                                                                // end of the test-build part

} // namespace PROTOLINK
