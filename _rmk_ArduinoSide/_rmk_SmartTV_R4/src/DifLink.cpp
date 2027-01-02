/**
 * File:        DifLink.cpp
 * Description: SmartTV <-> Diffuser UDP link. Owns the diffuser's own
 *              binary v1 frame transport (async non-blocking send,
 *              relay-pending queue so app-originated commands' ACKs are
 *              forwarded back to the right app seq), the auto-on/auto-off
 *              trigger logic tied to TV/UDPRAW/Motion/Ambient state, the
 *              idle-pulse state machine, and every DIFFUSER_* command
 *              sender (TurnOn/Shutdown/Parfum/ManualRefill/status+history
 *              queries).
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "DifLink.h"                                                 // this file's own declarations
#include "Globals.h"                                                 // DIF_UDP, DIF::State, TimeNow, TV/UDPRAW/MOTION/APP state
#include "Led.h"                                                     // LED::State.CurrentColor, LED::getLuxBrightness()
#include "Eeprom.h"                                                  // EE::Get()
#include "Net.h"                                                     // NET::IsConnected(), NET::Connected_Cached()
#include "AppLink.h"                                                 // APP::RelayDiffuserAck/History, APP::updStatus
#include "Debug.h"                                                   // DLOG_DIF/DLOGV_DIF macros
#include <Frame.h>                                                   // BuildFrame/ParseFrame, Pack/Unpack
#include <string.h>                                                  // (transitively used by payload packing)
#include <TimeLib.h>                                                 // hour()/minute()/second()/day()/month()/year() (Debug()'s auto-on log)

namespace DIF {                                                      // SmartTV <-> Diffuser link namespace

using namespace Proto;                                                // opcode/frame types live in the shared protocol namespace

static void idleTimerReset();                                        // forward declaration, defined below
static void logPush(uint8_t triggerBy, uint8_t mode, uint8_t effect); // forward declaration, defined below

/* -- async, non-blocking outbound send -------------------------------------
   Mirrors the original's difAsyncMsg/TickAsyncSend() design: Send() used to
   busy-wait up to DIF_UDP_TIMEOUT ms TWICE per call (beginPacket + endPacket)
   with no yield - a real, reproduced bug under rapid-fire Dual Color spam
   (150 back-to-back commands wedged UDP responsiveness completely). Fix:
   only stage the frame here; TickAsyncSend() (called every loop()) advances
   the handshake one non-blocking step at a time. A newer stage simply
   overwrites whatever's still in flight - only the freshest diffuser state
   ever matters for these "push current state" messages. */
#define DIF_TX_QUEUE  4                                               // staged frames waiting to go out
#define DIF_TX_MAX   24                                               // largest frame ever sent on this link is 16 bytes (turn-on, two colours)
static uint8_t       g_asyncFrame[DIF_TX_QUEUE][DIF_TX_MAX];          // ring of staged frames, so a status poll cannot overwrite a waiting command
static uint8_t       g_asyncLen[DIF_TX_QUEUE];                        // length of each staged frame, bytes
static uint8_t       g_asyncHead = 0;                                 // index of the oldest staged frame
static uint8_t       g_asyncCount = 0;                                // number of staged frames
static uint8_t       g_asyncPhase   = 0;   // 0=idle 1=awaiting beginPacket() 2=awaiting endPacket() // current async send phase
static unsigned long g_asyncPhaseAt = 0;                             // timestamp the current phase started, for timeout detection

/**
 * Builds a frame and stages it for TickAsyncSend() to transmit. A newer
 * stage simply overwrites whatever's still in flight.
 *
 * @param opcode     Opcode to send.
 * @param seq        Sequence id for this frame.
 * @param flags      Frame flags (e.g. ACK_REQ).
 * @param payload    Payload bytes, may be null.
 * @param payloadLen Payload byte length.
 * @returns void — stages the built frame as a side effect.
 */
static void stageFrame(Opcode opcode, uint8_t seq, uint8_t flags, const uint8_t *payload, size_t payloadLen) { // builds and stages an outbound frame
    if (!NET::Connected_Cached()) return;                             // no WiFi, nothing can be sent
    if (g_asyncCount >= DIF_TX_QUEUE) { DLOG_DIF("send queue full - opcode [%d] dropped", (int)opcode); return; } // link stalled, keep the older commands
    const uint8_t slot = (uint8_t)((g_asyncHead + g_asyncCount) % DIF_TX_QUEUE); // first free slot of the ring
    size_t n = BuildFrame(opcode, seq, flags, payload, payloadLen, g_asyncFrame[slot], DIF_TX_MAX); // assemble the frame in place
    if (n == 0) return;                                               // did not fit, nothing staged
    DLOGV_DIF("staged opcode [%d] seq [%d] [%d] bytes", (int)opcode, (int)seq, (int)n); // verbose log of the staged frame
    g_asyncLen[slot] = (uint8_t)n;                                    // remember how long it is
    g_asyncCount++;                                                   // hand it over to TickAsyncSend()
}

/**
 * Drops the oldest staged frame, sent or given up on, and moves to the next.
 *
 * @returns void.
 */
static void popFrame() {                                              // finishes with the oldest staged frame
    g_asyncHead = (uint8_t)((g_asyncHead + 1) % DIF_TX_QUEUE);        // advance to the next slot
    g_asyncCount--;                                                   // one frame fewer waiting
    g_asyncPhase = 0;                                                 // the next frame starts from scratch
}

/**
 * Advances the staged send by one non-blocking step. Call every loop()
 * iteration. No-op when nothing is staged.
 *
 * @returns void — advances the async send state machine as a side effect.
 */
void TickAsyncSend() {                                               // advances the staged UDP send by one non-blocking step
    if (g_asyncCount == 0) return;                                    // nothing staged

    if (g_asyncPhase == 0) {                                           // just staged - enter the beginPacket phase
        g_asyncPhase   = 1;                                             // move to phase 1
        g_asyncPhaseAt = millis();                                      // stamp the phase's start time
    }

    if (g_asyncPhase == 1) {                                           // awaiting beginPacket() to succeed
        if (DIF_UDP.beginPacket(DIF_TARGET_IP, DIF_UDP_PORT)) {        // packet successfully opened
            DIF_UDP.write(g_asyncFrame[g_asyncHead], g_asyncLen[g_asyncHead]); // hand the oldest frame to the modem
            g_asyncPhase   = 2;                                          // move to the endPacket phase
            g_asyncPhaseAt = millis();                                  // stamp this phase's start time
            return;                                                     // done for this tick
        }
        if (millis() - g_asyncPhaseAt >= DIF_UDP_TIMEOUT) {            // beginPacket() never succeeded in time
            DLOG_DIF("beginPacket() timed out after [%lu] ms - staged frame dropped", (unsigned long)DIF_UDP_TIMEOUT); // log the loss
            popFrame();                                               // give up on this frame
        }
        return;                                                         // done for this tick
    }

    if (g_asyncPhase == 2) {                                           // awaiting endPacket() to succeed
        if (DIF_UDP.endPacket() == 1) {                                // packet successfully sent
            popFrame();                                               // sent, move on to the next one
            return;                                                   // one step per tick
        }
        if (millis() - g_asyncPhaseAt >= DIF_UDP_TIMEOUT) {            // endPacket() never succeeded in time
            DLOG_DIF("endPacket() timed out after [%lu] ms - staged frame dropped", (unsigned long)DIF_UDP_TIMEOUT); // log the loss
            popFrame();                                               // give up on this frame
        }
    }
}

/* -- relay-pending queue ------------------------------------------------
   Same design as the original's DIFx::PendingCmdSeq/PendingAppSeq: queues
   a newly-sent command's {ourSeq, appSeq} pair so its eventual ACK (matched
   in Loop()'s dispatch) can be forwarded to the right app seq, even if
   another relayed command is sent before this one is answered. */
static uint8_t g_pendingRelayAppSeq = 0xFF;   // armed by ArmRelay(), consumed by the next SendCommand() // app seq to relay the next command's ACK to, 0xFF = none
static uint32_t s_maxSentAt    = 0;                                   // when SendMaxBrightness() last ran
static bool    s_testHold      = false;                               // the supply stability test owns the diffuser, see TurnOnMax()
static uint8_t s_modeAfterTest = 0;                                   // mode to go to when that test ends, 0 = off

/**
 * Arms the app seq that the next sendCommand() call's eventual ACK should
 * be relayed to.
 *
 * @param appSeq App-side sequence id to relay to.
 * @returns void — arms g_pendingRelayAppSeq as a side effect.
 */
void ArmRelay(uint8_t appSeq) {                                      // arms the next command's relay app-seq
    g_pendingRelayAppSeq = appSeq;                                     // store it for the next sendCommand() call to consume
}

/**
 * Queues a {cmdSeq, appSeq} relay pair, evicting the oldest entry if the
 * queue is full.
 *
 * @param cmdSeq Our own outgoing sequence id.
 * @param appSeq App-side sequence id to relay to, or 0xFF for none.
 * @returns void — pushes onto DIF::State's pending-relay queue as a side effect.
 */
static void pushPending(uint8_t cmdSeq, uint8_t appSeq) {            // queues a cmdSeq/appSeq relay pair, evicts oldest if full
    if (appSeq == 0xFF) return;                                       // no relay requested for this command
    if (DIF::State.PendingCount >= DIF_PENDING_ACK_MAX) {             // queue is full
        for (uint8_t i = 1; i < DIF_PENDING_ACK_MAX; i++) {            // shift every entry down by one
            DIF::State.PendingCmdSeq[i - 1] = DIF::State.PendingCmdSeq[i]; // shift the cmdSeq
            DIF::State.PendingAppSeq[i - 1] = DIF::State.PendingAppSeq[i]; // shift the appSeq
        }
        DIF::State.PendingCount = DIF_PENDING_ACK_MAX - 1;             // drop the oldest entry, make room for one more
    }
    DIF::State.PendingCmdSeq[DIF::State.PendingCount] = cmdSeq;        // append the new cmdSeq
    DIF::State.PendingAppSeq[DIF::State.PendingCount] = appSeq;        // append the new appSeq
    DIF::State.PendingCount++;                                         // grow the queue
}

/**
 * Finds and removes the pending relay entry matching a given cmdSeq.
 *
 * @param cmdSeq    The cmdSeq to search for.
 * @param outAppSeq Out-param, set to the matched appSeq if found.
 * @returns true if a matching entry was found and removed.
 */
static bool popPendingByCmdSeq(uint8_t cmdSeq, uint8_t &outAppSeq) { // finds and removes a pending relay entry by cmdSeq
    for (uint8_t i = 0; i < DIF::State.PendingCount; i++) {           // scan the queue for a match
        if (DIF::State.PendingCmdSeq[i] == cmdSeq) {                   // found it
            outAppSeq = DIF::State.PendingAppSeq[i];                    // return its appSeq
            for (uint8_t j = i + 1; j < DIF::State.PendingCount; j++) { // shift every later entry down by one
                DIF::State.PendingCmdSeq[j - 1] = DIF::State.PendingCmdSeq[j]; // shift the cmdSeq
                DIF::State.PendingAppSeq[j - 1] = DIF::State.PendingAppSeq[j]; // shift the appSeq
            }
            DIF::State.PendingCount--;                                  // shrink the queue
            return true;                                                // report found + removed
        }
    }
    return false;                                                       // no match found
}

/**
 * Checks whether a given app seq is currently awaiting relay.
 *
 * @param appSeq App-side sequence id to check.
 * @returns true if appSeq is currently in the pending-relay queue.
 */
bool IsAppSeqPending(uint8_t appSeq) {                               // checks whether an app seq is awaiting relay
    for (uint8_t i = 0; i < DIF::State.PendingCount; i++) {           // scan the queue
        if (DIF::State.PendingAppSeq[i] == appSeq) return true;        // found a match
    }
    return false;                                                       // not currently pending
}

/**
 * Flushes every still-pending relayed command with the given result (e.g.
 * on a status no-reply timeout) and empties the queue.
 *
 * @param result Result code to report for every pending entry.
 * @returns void — relays result to every pending entry and clears the queue as a side effect.
 */
void FlushPending(Proto::AckResult result) {                        // resolves every pending relay with a given result
    for (uint8_t i = 0; i < DIF::State.PendingCount; i++) {           // walk every pending entry
        APP::RelayDiffuserAck(DIF::State.PendingAppSeq[i], result);   // relay this result to the app
    }
    DIF::State.PendingCount = 0;                                      // empty the queue
}

/**
 * Stages a command frame with ACK_REQ set, queuing relayAppSeq (armed via
 * ArmRelay(), 0xFF = none/autonomous) so the eventual ACK is forwarded to
 * the right app seq.
 *
 * @param opcode Opcode to send.
 * @param payload Payload bytes, may be null.
 * @param len     Payload byte length.
 * @returns void — stages the command and queues its relay entry as a side effect.
 */
static void sendCommand(Opcode opcode, const uint8_t *payload, size_t len) { // stages a command with a new seq, queues its relay entry
    uint8_t seq = (uint8_t)(DIF::State.CmdSeq + 1);                    // next outgoing sequence id
    DIF::State.CmdSeq = seq;                                            // commit the advanced sequence counter
    pushPending(seq, g_pendingRelayAppSeq);                            // queue the relay entry (no-op if 0xFF)
    g_pendingRelayAppSeq = 0xFF;                                       // consume the armed relay, back to "none"
    stageFrame(opcode, seq, (uint8_t)Flag::ACK_REQ, payload, len);     // stage the frame for TickAsyncSend()
}

/**
 * Opens the DIF UDP socket on DIF_UDP_PORT. Call after any WiFi reconnect.
 *
 * @returns void — (re)opens the diffuser UDP socket as a side effect.
 */
void UdpSet() {                                                       // opens the diffuser UDP socket on DIF_UDP_PORT
    DIF_UDP.begin(DIF_UDP_PORT);                                       // bind the socket
}

/**
 * Initialises the diffuser UDP socket, then registers the two locked
 * repeating background tasks: StatusCheck (polls status every
 * DIF_STATUS_CHECK_S) and IdleCheck (idle-pulse state machine, every
 * DIF_IDLE_CHECK_S). Call once in setup().
 *
 * @returns void — opens the socket and schedules the background tasks as a side effect.
 */
void Setup() {                                                        // opens the socket and schedules diffuser background tasks
    if (NET::IsConnected()) {                                          // WiFi already up - open the socket now
        UdpSet();                                                       // open the socket
    }

    SCHED::AddTask("DIF_Setup", "StatusCheck", StatusCheck, SCHED::Unit::S, DIF_STATUS_CHECK_S, 0, true); // register the periodic status poll
    SCHED::AddTask("DIF_Setup", "IdleCheck", IdleCheck, SCHED::Unit::S, DIF_IDLE_CHECK_S, 0, true); // register the idle-pulse state machine
}

/**
 * Handles an ACK frame from the diffuser: relays the result to the app if
 * this cmdSeq had a relay armed, and mirrors the result into
 * DIF::State.CmdResult for local diagnostics.
 *
 * @param f Parsed incoming ACK frame.
 * @returns void — relays the result and updates local state as a side effect.
 */
static void handleAck(const ParsedFrame &f) {                       // processes a diffuser ACK, relays to the app if armed
    AckPayload p{};                                                    // decoded ACK payload
    if (!Unpack(f.payload, f.payloadLen, p)) return;                  // malformed payload, ignore
    DIF::State.CmdResult = p.result;                                   // mirror the result for local diagnostics

    uint8_t appSeq;                                                    // matched app seq, if this was a relayed command
    bool relayed = popPendingByCmdSeq(f.seq, appSeq);                  // look up and remove any pending relay entry
    if (relayed) {                                                      // this was an app-originated command
        APP::RelayDiffuserAck(appSeq, (Proto::AckResult)p.result);     // relay the real result back to the app
    }
    DLOGV_DIF("ack seq=[%d] result=[%d] relayed=[%d]", (int)f.seq, (int)p.result, (int)relayed); // verbose log of the ACK
}

/**
 * Handles an unsolicited/polled TELEM_DIFFUSER_STATUS frame - updates the
 * local mirror and pushes the app's own status packet so the diffuser dot
 * updates immediately without the app having to poll separately.
 *
 * @param f Parsed incoming status frame.
 * @returns void — updates the local diffuser status mirror and pushes an app update as a side effect.
 */
static void handleStatus(const ParsedFrame &f) {                    // updates the local diffuser status mirror, pushes an app update
    TelemDiffuserStatusPayload s{};                                    // decoded status payload
    if (!Unpack(f.payload, f.payloadLen, s)) return;                  // malformed payload, ignore

    bool wasForced = DIF::State.ForcedShutdown;                        // capture the pre-update lock state, to detect a real change below

    DIF::State.Mode              = s.mode;                             // update the cached mode
    DIF::State.ForcedShutdown    = s.forced_shutdown != 0;             // update the cached force-shutdown lock state
    DIF::State.StripStatus       = s.strip;                            // update the cached strip status
    DIF::State.ParfumMin         = s.parfum_min;                       // update the cached parfum-remaining minutes
    DIF::State.UsageAccumMin     = s.usage_min;                        // update the cached accumulated usage minutes
    DIF::State.UsageAvgMin       = s.avg_min;                          // update the cached average cycle minutes
    DIF::State.UsageRefillCount  = s.refill_count;                     // update the cached refill history count
    DIF::State.UsageTotalRefills = s.lifetime_refills;                 // update the cached lifetime refill count
    DIF::State.LastStatusTime    = TimeNow;                            // stamp this as the last time status was received

    DLOGV_DIF("status mode=[%d] strip=[%d] parfumMin=[%d] usageAccumMin=[%d] refillCount=[%d]",
        (int)s.mode, (int)s.strip, (int)s.parfum_min, (int)s.usage_min, (int)s.refill_count); // verbose log of the status

    // Forwards the app's force-shutdown lock banner data only on an actual
    // change - comparing against DIF::State.ForcedShutdown's own pre-update
    // value above needs no new dirty-gate variable (unlike updStatus()'s
    // other dirty-gated pushes), and relaying f.payload raw (same pattern
    // as RelayDiffuserHistory() - no repacking) needs no new buffer either.
    // Both matter on this board, whose free RAM is down to a razor-thin
    // margin against its fixed heap/stack reservation.
    if (wasForced != DIF::State.ForcedShutdown) APP::RelayDiffuserStatus(f.payload, f.payloadLen); // lock state changed - forward the raw frame

    // The diffuser owns its strip maximum; follow it, unless a new value is
    // still on its way there and this report is older.
    if (s.max_brightness != EE::Get(EE_DIF_MAX) && s.max_brightness >= LED_MAX_LOWEST
            && TimeNow - s_maxSentAt > 2000) { // it holds another value
        EE::Set(EE_DIF_MAX, s.max_brightness);                        // take it over
        EE::WriteTime();                                              // and save it later
        APP::SendSetting(EE_DIF_MAX);                                 // the app shows it too
    }

    APP::updStatus("DIF::handleStatus");                               // push an app status update immediately
}

/**
 * Handles a TELEM_DIFFUSER_HISTORY reply - relayed straight through to the
 * app unchanged, on the spot. Deliberately NOT cached in DIF::State
 * (bulkier and rarely needed, no reason to keep a stale copy between
 * requests, same reasoning as the original).
 *
 * @param f Parsed incoming history frame.
 * @returns void — relays the history payload to the app as a side effect.
 */
static void handleHistory(const ParsedFrame &f) {                   // relays a history reply straight through to the app
    DLOGV_DIF("history [%d] bytes, relaying to app", (int)f.payloadLen); // verbose log of the relay
    APP::RelayDiffuserHistory(f.payload, f.payloadLen);               // relay the raw payload unchanged
}

/**
 * Receives and dispatches one incoming UDP frame from the diffuser per
 * loop() iteration. Call every loop() iteration.
 *
 * @returns void — receives and dispatches one diffuser frame as a side effect.
 */
void Loop() {                                                        // receives/dispatches one diffuser UDP frame per call
    if (!NET::Connected_Cached()) return;                              // no WiFi - nothing to receive

    static uint8_t difPollPhase = 1;                                   // rotating phase counter, throttles polling
    if (++difPollPhase % 3 != 1) return;                               // only poll on every 3rd call

    int pkSize = DIF_UDP.parsePacket();                                // check for (and begin reading) a waiting packet
    if (pkSize <= 0) return;                                           // nothing waiting
    if (pkSize >= DIF_UDP_MAX_BUFFER_SIZE) { DIF_UDP.flush(); return; } // oversized packet, discard it

    static uint8_t recvBuff[DIF_UDP_MAX_BUFFER_SIZE];                  // reusable receive buffer
    int len = DIF_UDP.read(recvBuff, DIF_UDP_MAX_BUFFER_SIZE - 1);     // read the packet into the buffer
    if (len <= 0) return;                                              // read failed or empty

    ParsedFrame f = ParseFrame(recvBuff, (size_t)len);                 // parse the raw bytes into a structured frame
    if (!f.ok) return;                                                 // malformed frame, ignore

    DLOGV_DIF("recv opcode=[%d] len=[%d] seq=[%d] isAck=[%d]", (int)f.opcode, len, (int)f.seq, (int)(f.flags & (uint8_t)Flag::IS_ACK)); // verbose log of the receive

    if (f.flags & (uint8_t)Flag::IS_ACK) { handleAck(f); return; }     // ACK frame - handle and stop here

    switch ((Opcode)f.opcode) {                                        // dispatch telemetry by opcode
        case Opcode::TELEM_DIFFUSER_STATUS:  handleStatus(f);  break; // status push
        case Opcode::TELEM_DIFFUSER_HISTORY: handleHistory(f); break; // history reply
        default: break;   // LOG/others from the diffuser - no local sink yet
    }
}

/**
 * Locked, repeating task: polls DIFFUSER_STATUS_QUERY every
 * DIF_STATUS_CHECK_S and detects no-reply timeouts by comparing
 * LastStatusTime against LastRequestTime from the previous tick. A single
 * lost answer is normal on WiFi, so only DIF_MISSED_MAX of them in a row
 * mark DIF::State.Mode = DIF_MODE_NO_RESPONSE and drop the stale parfum
 * mirror. Polls missed while our own WiFi is down say nothing about the
 * diffuser and are not counted. Every missed poll flushes the pending
 * relayed commands, so the app isn't left waiting forever.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — polls status and detects no-reply timeouts as a side effect.
 */
void StatusCheck(SCHED::TaskId taskId) {                              // periodic status poll + no-reply timeout detection
    (void)taskId;                                                     // unused parameter, silence the warning
    static uint8_t missed = 0;                                        // unanswered polls in a row
    const bool unanswered = DIF::State.LastRequestTime != 0 && (int32_t)(DIF::State.LastStatusTime - DIF::State.LastRequestTime) < 0; // the last poll got no answer (signed difference, safe across the millis() rollover)
    if (!unanswered || !NET::Connected_Cached()) missed = 0;          // it answers, or we cannot tell without our own WiFi
    else if (missed < DIF_MISSED_MAX) missed++;                       // one more in a row
    if (unanswered) FlushPending(AckResult::UNREACHABLE);             // resolve every pending relay as unreachable
    if (missed >= DIF_MISSED_MAX) {                                   // silent for too long
        DIF::State.Mode = DIF_MODE_NO_RESPONSE;                       // mark the diffuser as unresponsive
        DIF::State.ParfumMin = 0;                                     // drop the now-stale parfum mirror
        APP::updStatus("DIF::StatusCheck");                           // push the no-response state to the app
    }                                                                 // end of the silent case

    DIF::State.LastRequestTime = TimeNow;                              // record this request's timestamp
    RequestStatus(false);                                              // issue the routine (non-verbose) status poll
}

/**
 * Locked, repeating task driving the entire idle-pulse state machine
 * (wait -> on -> off) - single task, no nested one-shot spawned for the
 * on-duration; everything is timed off TimeNow snapshots checked on every
 * tick of this same task. See the original DIF::IdleCheck()'s header
 * comment for the full state description (unchanged logic here).
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — advances the idle-pulse state machine as a side effect.
 */
void IdleCheck(SCHED::TaskId taskId) {                              // drives the idle-pulse wait/on/off state machine
    (void)taskId;                                                      // unused parameter, silence the warning
    if (DIF::State.ParfumMin > 0) {                                    // a parfum window is active - idle pulsing must not interfere
        idleTimerReset();                                               // reset the idle timer/flag
        return;                                                         // nothing more to do this tick
    }
    // The app's force-shutdown lock is engaged - don't start a new idle
    // pulse (it would just get BLOCKED at the diffuser anyway), and
    // critically, don't let a pulse already in flight reach its own
    // end-of-pulse Shutdown() call below: that's a genuine DIFFUSER_SHUTDOWN
    // from the diffuser's point of view, and would clear the lock exactly
    // like the user turning it back on - defeating "shut down for this
    // session" every idle-pulse cycle.
    if (DIF::State.ForcedShutdown) {                                    // diffuser is force-shut-down - idle pulsing must not interfere
        idleTimerReset();                                               // reset the idle timer/flag
        return;                                                         // nothing more to do this tick
    }
    if (DIF::State.IdlePulseActive) {                                  // currently in the "on" phase of an idle pulse
        const uint8_t  onMin = EE::Get(EE_DIF_IDLE_ON_MIN);            // configured pulse-on duration, minutes
        const uint32_t onMs  = (uint32_t)onMin * 60000UL;               // converted to milliseconds
        if ((TimeNow - DIF::State.IdlePulseStart) < onMs) return;      // still within the on-duration - nothing to do yet

        Shutdown();                                                     // on-duration elapsed - shut the diffuser off
        DIF::State.IdlePulseActive = false;                             // leave the "on" phase
        idleTimerReset();                                               // reset the idle timer for the next wait cycle
        return;                                                         // done for this tick
    }

    const uint8_t waitMin = EE::Get(EE_DIF_IDLE_WAIT_MIN);             // configured idle-wait duration, minutes
    if (waitMin == 0) return;                                          // idle pulsing disabled
    const uint8_t idleMode = EE::Get(EE_DIF_IDLE_MODE);                // configured idle-pulse dispense mode
    if (idleMode == 0) return;                                         // no idle mode configured

    if (ActiveModeSetting() != 0xFF) {                                 // some other trigger source is active right now
        idleTimerReset();                                               // idle pulsing doesn't apply while a real source is running
        return;                                                         // nothing more to do
    }

    const uint32_t idleMs = (uint32_t)waitMin * 60000UL;                // configured wait duration, converted to milliseconds
    if ((TimeNow - DIF::State.IdleTimerReset) < idleMs) return;        // haven't waited long enough yet

    const uint8_t onMin = EE::Get(EE_DIF_IDLE_ON_MIN);                 // configured pulse-on duration, minutes
    if (onMin == 0) return;                                            // no on-duration configured - nothing to pulse

    DIF::State.IdlePulseActive = true;                                 // enter the "on" phase
    DIF::State.IdlePulseStart  = TimeNow;                               // stamp when this pulse started
    logPush(difTrigIdle, idleMode, 0);                                  // record this trigger in the diffuser log ring
    DIF_Colorx black = { 0, 0, 0, 0, 0, 0 };                            // idle pulses always use black (no colour override)
    TurnOn(idleMode, 0, &black);                                        // turn the diffuser on for this idle pulse
}

/**
 * Resolves which EE_DIF_MODE_* setting matches the currently active
 * trigger source (priority TV > UDPRAW > MOTION > Ambient Mode).
 *
 * @returns EE_DIF_MODE_* setting index, or 0xFF if nothing is active.
 */
uint8_t ActiveModeSetting() {                                        // resolves which EE_DIF_MODE setting is currently active
    if (TV::State.Status)     return EE_DIF_MODE_TV;                   // TV takes top priority
    if (UDPRAW::State.Status) return EE_DIF_MODE_UDPRAW;               // then ambilight/UDPRAW
    const bool motionActive = (MOTION::State.Status == motCOM || MOTION::State.Status == motBED); // motion active in either zone
    if (motionActive)  return EE_DIF_MODE_MOTION;                      // then motion
    if (APP::Am.Status)      return EE_DIF_MODE_AMBIENT;               // then ambient mode
    return 0xFF;                                                        // nothing active
}

// Free functions, not member access, so these don't collide with the
// DIF::State.IdleTimerReset/LOG[] fields of the same name.
/**
 * Resets the idle timer and clears the pulse-active flag.
 *
 * @returns void — resets DIF::State's idle-timer fields as a side effect.
 */
static void idleTimerReset() {                                      // resets the idle timer, clears the pulse-active flag
    DIF::State.IdleTimerReset  = TimeNow;                             // restart the idle wait window from now
    DIF::State.IdlePulseActive = false;                                // clear the "currently pulsing" flag
}

/**
 * Pushes a new entry into the diffuser trigger log ring, shifting every
 * older entry down by one.
 *
 * @param triggerBy What triggered this dispense (TV/UDPRAW/Motion/Ambient/Idle).
 * @param mode      Dispense mode used.
 * @param effect    Dispense effect used.
 * @returns void — pushes into DIF::State.LOG[] as a side effect.
 */
static void logPush(uint8_t triggerBy, uint8_t mode, uint8_t effect) { // pushes a new entry into the diffuser trigger log ring
    for (int i = DIF_LOG_INDEX_MAX - 1; i > 0; i--) {                  // shift every entry down by one, oldest falls off the end
        DIF::State.LOG[i] = DIF::State.LOG[i - 1];                     // shift this entry
    }
    DIF::State.LOG[0].epoch     = RTC_TimeClient.getEpochTime();       // stamp the new entry with the current epoch
    DIF::State.LOG[0].TriggerBy = triggerBy;                            // record the trigger source
    DIF::State.LOG[0].Mode      = mode;                                 // record the dispense mode
    DIF::State.LOG[0].Effect    = effect;                               // record the dispense effect
}

/**
 * Shuts the diffuser off only when ALL activity sources have gone idle -
 * no-op if any source is still active. Called by TV::Off(), UDPRAW::End(),
 * MOTION's off-fade completion, ambient mode OFF.
 *
 * @returns void — may shut the diffuser off as a side effect.
 */
void AutoOff() {                                                      // shuts the diffuser off only if no source is active
    if (ActiveModeSetting() != 0xFF) return;                           // some other source is still active - don't shut off
    DLOG_DIF("all sources idle - auto shutdown");                       // log the auto-shutdown
    idleTimerReset();                                                   // reset the idle timer for the next wait cycle
    Shutdown();                                                         // shut the diffuser off
}

/**
 * Turns the diffuser on via EE settings when any activity source becomes
 * active. No-op if the mode stored in EE is 0 (disabled by the user for
 * that source).
 *
 * @param eeModeSetting EE_DIF_MODE_* setting id for the newly-active source.
 * @param colorOverride Explicit colour, or NULL to derive live from whatever's currently lit.
 * @returns void — turns the diffuser on per EE settings as a side effect.
 */
void AutoOn(uint8_t eeModeSetting, const DIF_Colorx *colorOverride) { // turns the diffuser on per EE settings for a trigger source
    const uint8_t mode   = EE::Get(eeModeSetting);                     // configured dispense mode for this source
    const uint8_t effect = EE::Get(EE_DIF_EFFECT);                     // configured dispense effect
    if (mode == 0) return;                                             // disabled for this source
    idleTimerReset();                                                  // a real source is now active - idle pulsing doesn't apply
    const uint8_t trig = (eeModeSetting == EE_DIF_MODE_TV)      ? difTrigTV      : // which source is switching the diffuser on, for the log
                         (eeModeSetting == EE_DIF_MODE_UDPRAW)   ? difTrigUDPRAW  : // ambilight or motion, otherwise ambient mode
                         (eeModeSetting == EE_DIF_MODE_MOTION)   ? difTrigMotion  : difTrigAmbient; // map the setting id to its trigger-log constant
    DLOG_DIF("auto-on trigger [%d] mode [%d] effect [%d]", (int)trig, mode, effect); // log the auto-on
    logPush(trig, mode, effect);                                        // record this trigger in the diffuser log ring
    TurnOn(mode, effect, colorOverride);                                // turn the diffuser on
}

/**
 * Averages whatever the LED strip is currently showing into one or two RGB
 * colours - same "non-black" lit-pixel test as the original.
 *
 * @param dual Also split at the midpoint into r2/g2/b2 (left/right pair for the TV's own dual-colour mode).
 * @param out  Out-param, filled with the computed average color(s).
 * @returns void — fills out with the averaged color(s) as a side effect.
 */
static void colorFromCurrentLEDs(bool dual, DIF_Colorx &out) {      // averages the current LED colours into one/two RGB values
    uint16_t sumR = 0, sumG = 0, sumB = 0, cnt = 0;                     // running sums/count for the left (or only) half
    uint16_t sumR2 = 0, sumG2 = 0, sumB2 = 0, cnt2 = 0;                 // running sums/count for the right half, if dual
    const int half = LED_NUM_TOTAL / 2;                                 // midpoint index, used only when dual

    for (int i = 0; i < LED_NUM_TOTAL; i++) {                           // walk every physical LED
        const CRGB &c = LED::State.CurrentColor[i];                     // this LED's current color
        if ((c.r + c.g + c.b) == 0) continue;                           // skip unlit ("off") pixels
        if (dual && i >= half) { sumR2 += c.r; sumG2 += c.g; sumB2 += c.b; cnt2++; } // accumulate into the right half
        else                   { sumR  += c.r; sumG  += c.g; sumB  += c.b; cnt++;  } // accumulate into the left (or only) half
    }

    out.r1 = cnt  ? (uint8_t)(sumR  / cnt)  : 255;                     // average red, or white if nothing was lit
    out.g1 = cnt  ? (uint8_t)(sumG  / cnt)  : 255;                     // average green, or white if nothing was lit
    out.b1 = cnt  ? (uint8_t)(sumB  / cnt)  : 255;                     // average blue, or white if nothing was lit
    if (dual) {                                                         // caller wants a split result
        out.r2 = cnt2 ? (uint8_t)(sumR2 / cnt2) : out.r1;               // average red for the right half, or mirror the left
        out.g2 = cnt2 ? (uint8_t)(sumG2 / cnt2) : out.g1;               // average green for the right half, or mirror the left
        out.b2 = cnt2 ? (uint8_t)(sumB2 / cnt2) : out.b1;               // average blue for the right half, or mirror the left
    }
}

/**
 * Re-pushes mode/effect to the diffuser right now, if any source is
 * active. No-op if nothing's active. Call after anything that changes
 * EE_HB_DUAL_COLOR/EE_DIF_EFFECT/any EE_DIF_MODE_* while a source may
 * already be running.
 *
 * @param colorOverride Explicit colour, or NULL to derive live from whatever's currently lit.
 * @returns void — may re-push the current mode/effect as a side effect.
 */
void PushLiveIfActive(const DIF_Colorx *colorOverride) {            // re-pushes current mode/effect if a source is active
    const uint8_t activeModeSetting = ActiveModeSetting();             // which source (if any) is currently active
    if (activeModeSetting != 0xFF) {                                   // a source is active
        TurnOn(EE::Get(activeModeSetting), EE::Get(EE_DIF_EFFECT), colorOverride); // re-push with the freshest settings
    }
}

/**
 * Sends DIFFUSER_TURN_ON. Wire payload mirrors the Diffuser's own
 * ProtoLink.cpp::handleTurnOn() parse exactly: mode(1) + dual-flag(1) +
 * r1g1b1(3) [+ r2g2b2(3) if dual] + brightness(1) + effect(1) + speedMs(1).
 * Dual vs single is decided by EE_HB_DUAL_COLOR - the diffuser only ever
 * splits when the TV strip itself is in dual colour mode. Brightness is
 * EE_DIF_BRIGHTNESS run through the same lux-compensation the TV strip
 * uses, then rescaled from [0,LED_BRIGHTNESS_MAX] to [0,255] so the
 * diffuser gets its full range.
 *
 * @param mode          Dispense mode.
 * @param effect        Dispense effect.
 * @param colorOverride Explicit colour, or NULL to derive live from whatever's currently lit.
 * @returns void — sends the DIFFUSER_TURN_ON command as a side effect.
 */
void TurnOn(uint8_t mode, uint8_t effect, const DIF_Colorx *colorOverride) { // sends DIFFUSER_TURN_ON with mode/color/brightness/effect
    if (mode > DIF_MODE_MAX || effect > DIF_EFFECT_COUNT) return;      // out-of-range mode/effect, ignore
    if (s_testHold) { s_modeAfterTest = mode; g_pendingRelayAppSeq = 0xFF; return; } // the supply test owns the diffuser, do this afterwards

    const bool    dual       = EE::Get(EE_HB_DUAL_COLOR);              // whether the TV strip is currently in dual-colour mode
    const uint8_t rawBr      = (uint8_t)constrain(LED::getLuxBrightness(EE::Get(EE_DIF_BRIGHTNESS)), 0, LED_BRIGHTNESS_MAX); // lux-compensated brightness, TV scale
    const uint8_t brightness = (uint8_t)constrain(map(rawBr, 0, LED_BRIGHTNESS_MAX, 0, 255), 0, 255); // rescaled to the diffuser's 0-255 range
    const uint8_t speedMs    = EE::Get(EE_DIF_SPEED);                   // configured effect speed
    DIF_Colorx c = {};                                                // colours to send, all channels start defined
    if (colorOverride) c = *colorOverride;                              // use the caller's explicit override
    else                colorFromCurrentLEDs(dual, c);                  // otherwise derive from what's currently lit

    uint8_t payload[11];                                                 // wire payload buffer, max size (dual case)
    payload[0] = mode;                                                   // dispense mode
    payload[1] = dual ? 1 : 0;                                           // dual-color flag
    payload[2] = c.r1; payload[3] = c.g1; payload[4] = c.b1;            // left (or only) color
    size_t off = 5;                                                      // write cursor, advances past the common fields
    if (dual) { payload[5] = c.r2; payload[6] = c.g2; payload[7] = c.b2; off = 8; } // right color, only when dual
    payload[off]     = brightness;                                       // brightness, after whichever color fields were written
    payload[off + 1] = effect;                                           // dispense effect
    payload[off + 2] = speedMs;                                          // effect speed

    sendCommand(Opcode::DIFFUSER_TURN_ON, payload, off + 3);            // send the complete payload
}

/**
 * Switches the diffuser to its highest load for the supply stability test
 * and holds it there: until RestoreAfterTest() the normal turn-on, colour
 * and shutdown requests are only remembered, not sent (a light sensor or
 * colour change would otherwise replace the white within seconds). May be
 * called again to repeat the command in case a packet got lost.
 * The settings are not changed; the diffuser applies its own maximum.
 *
 * @returns void - sends the DIFFUSER_TURN_ON command as a side effect.
 */
void TurnOnMax() {                                                    // continuous, white, full brightness
    if (!s_testHold) { s_testHold = true; s_modeAfterTest = State.Mode; } // first call: remember what it does now
    const uint8_t payload[8] = { 1, 0, 255, 255, 255, 255, 0, EE::Get(EE_DIF_SPEED) }; // mode 1 (continuous), one colour, white, brightness, no effect, speed
    sendCommand(Opcode::DIFFUSER_TURN_ON, payload, sizeof(payload));  // send it
}

/**
 * Ends the hold of TurnOnMax() and puts the diffuser back. An active
 * source (TV, motion, ...) decides first, otherwise the last mode asked for
 * during the test, or the one from before it.
 *
 * @returns void - sends one command as a side effect, none without a hold.
 */
void RestoreAfterTest() {                                             // puts back what TurnOnMax() replaced
    if (!s_testHold) return;                                          // not held, or a forced shutdown ended it
    s_testHold = false;                                               // normal requests go out again
    const uint8_t setting = ActiveModeSetting();                      // which source is active now
    if (setting != 0xFF && EE::Get(setting) != 0) { PushLiveIfActive(); return; } // that one decides
    if (s_modeAfterTest == 0) Shutdown();                             // it was off, or was asked to go off
    else TurnOn(s_modeAfterTest, EE::Get(EE_DIF_EFFECT));             // it was on by hand
}

/**
 * Sends DIFFUSER_SHUTDOWN. While a parfum window is active, the diffuser
 * queues this instead of applying it immediately.
 *
 * @returns void — sends the DIFFUSER_SHUTDOWN command as a side effect.
 */
void Shutdown() {                                                     // sends the DIFFUSER_SHUTDOWN command
    if (s_testHold) { s_modeAfterTest = 0; g_pendingRelayAppSeq = 0xFF; return; } // the supply test owns the diffuser, do this afterwards
    sendCommand(Opcode::DIFFUSER_SHUTDOWN, NULL, 0);                   // no payload needed
}

/**
 * Sends DIFFUSER_FORCE_SHUTDOWN - the app's "shut down for this session"
 * option: shuts the diffuser down immediately and locks it against any
 * further mode-changing command until a plain DIFFUSER_SHUTDOWN is
 * received (see ProtoLink.cpp's dispatch() on the Diffuser side).
 *
 * @returns void — sends the DIFFUSER_FORCE_SHUTDOWN command as a side effect.
 */
void ForceShutdown() {                                                // sends the DIFFUSER_FORCE_SHUTDOWN command
    s_testHold = false;                                                // the user's lock wins over the supply test
    sendCommand(Opcode::DIFFUSER_FORCE_SHUTDOWN, NULL, 0);             // no payload needed
}

/**
 * Sends DIFFUSER_PARFUM_START/CANCEL.
 *
 * @param minutes 1..DIF_PARFUM_MAX_MIN starts a timed run; 0 cancels
 *                (dispatched as PARFUM_CANCEL instead, per the opcode
 *                table's split vs. the original's single "Dp0000" overload).
 * @param mode    Dispense pattern, 1..DIF_MODE_MAX (ignored when cancelling).
 * @returns void — sends the parfum start/cancel command as a side effect.
 */
void Parfum(uint16_t minutes, uint8_t mode) {                        // sends parfum start (or cancel if 0 minutes)
    if (minutes > DIF_PARFUM_MAX_MIN) return;                          // out-of-range duration, ignore

    if (minutes == 0) {                                                 // 0 minutes means "cancel"
        ParfumCancel();                                                  // dispatch as a cancel instead
        return;                                                         // done
    }

    DiffuserParfumStartPayload p{};                                     // wire payload struct
    p.minutes = minutes;                                                 // set the requested duration
    p.mode    = mode;                                                    // set the requested dispense pattern
    uint8_t buf[DIFFUSER_PARFUM_START_SIZE];                             // packed payload buffer
    size_t n = Pack(p, buf);                                             // pack the struct into wire bytes
    sendCommand(Opcode::DIFFUSER_PARFUM_START, buf, n);                 // send the start command
}

/**
 * Sends DIFFUSER_PARFUM_CANCEL.
 *
 * @returns void — sends the parfum cancel command as a side effect.
 */
void ParfumCancel() {                                                 // sends the DIFFUSER_PARFUM_CANCEL command
    sendCommand(Opcode::DIFFUSER_PARFUM_CANCEL, NULL, 0);               // no payload needed
}

/**
 * Sends DIFFUSER_MANUAL_REFILL - tells the diffuser a manual refill just
 * happened (banks the current usage cycle, resets the accumulator, clears
 * any out-of-water alert). Applied instantly on the diffuser's side.
 *
 * @returns void — sends the manual-refill command as a side effect.
 */
void ManualRefill() {                                                 // sends the DIFFUSER_MANUAL_REFILL command
    sendCommand(Opcode::DIFFUSER_MANUAL_REFILL, NULL, 0);               // no payload needed
}

/**
 * Sends the strip maximum (setting EE_DIF_MAX) to the diffuser, which keeps
 * it in its own EEPROM. Our setting only mirrors it, see handleStatus().
 *
 * @returns void - sends one command as a side effect.
 */
void SendMaxBrightness() {                                            // forwards the strip maximum
    const uint8_t level = EE::Get(EE_DIF_MAX);                          // value just set by the app or PC
    s_maxSentAt = TimeNow;                                            // ignore older reports for a moment
    sendCommand(Opcode::DIFFUSER_SET_MAX_BRIGHTNESS, &level, 1);        // send it
}

/**
 * Sends DIFFUSER_STATUS_QUERY.
 *
 * @param verbose false for the routine periodic poll (StatusCheck) - true
 *                for an explicit app-requested check, which also forces
 *                every dirty-gated status field to resend regardless of
 *                whether it actually changed (see APP::updStatus's force path).
 * @returns void — sends the status query command as a side effect.
 */
void RequestStatus(bool verbose) {                                   // sends the DIFFUSER_STATUS_QUERY command
    DiffuserStatusQueryPayload p{};                                     // wire payload struct
    p.verbose = verbose ? 1 : 0;                                        // set the verbose flag
    uint8_t buf[DIFFUSER_STATUS_QUERY_SIZE];                            // packed payload buffer
    size_t n = Pack(p, buf);                                            // pack the struct into wire bytes
    sendCommand(Opcode::DIFFUSER_STATUS_QUERY, buf, n);                 // send the query
}

/**
 * Sends DIFFUSER_HISTORY_QUERY - on-demand only, reply relayed straight
 * through to the app by handleHistory(), not cached locally.
 *
 * @returns void — sends the history query command as a side effect.
 */
void RequestHistory() {                                               // sends the DIFFUSER_HISTORY_QUERY command
    sendCommand(Opcode::DIFFUSER_HISTORY_QUERY, NULL, 0);               // no payload needed
}

/**
 * Sends DIFFUSER_HISTORY_REMOVE for one one-based history index, relaying
 * the diffuser's ack to the given app seq.
 *
 * @param index       One-based history entry index to remove.
 * @param relayAppSeq App-side sequence id to relay the eventual ACK to.
 * @returns void — sends the history-remove command and arms its relay as a side effect.
 */
void RemoveHistoryEntry(uint8_t index, uint8_t relayAppSeq) {       // sends DIFFUSER_HISTORY_REMOVE, arms its relay
    ArmRelay(relayAppSeq);                                              // arm this command's ACK to relay to the app
    DiffuserHistoryRemovePayload p{};                                   // wire payload struct
    p.index = index;                                                    // set the entry index to remove
    uint8_t buf[DIFFUSER_HISTORY_REMOVE_SIZE];                          // packed payload buffer
    size_t n = Pack(p, buf);                                            // pack the struct into wire bytes
    sendCommand(Opcode::DIFFUSER_HISTORY_REMOVE, buf, n);               // send the command
}

/**
 * Looks up the display name for a diffuser effect id.
 *
 * @param effect Effect id to look up.
 * @returns The effect's display name, or "UNKNOWN" if out of range.
 */
const char* getEffectName(uint8_t effect) {                          // looks up a diffuser effect's display name
    if (effect > DIF_EFFECT_COUNT) return "UNKNOWN";                   // out of range
    return (const char*)pgm_read_ptr(&DIF_EFFECT_NAMES[effect]);       // read the PROGMEM name table entry
}

/**
 * Looks up the display name for a diffuser mode id.
 *
 * @param mode Mode id to look up (1-based).
 * @returns The mode's display name, or "UNKNOWN" if out of range.
 */
const char* getModeName(uint8_t mode) {                              // looks up a diffuser mode's display name
    if (mode < 1 || mode > DIF_MODE_MAX) return "UNKNOWN";             // out of range
    return (const char*)pgm_read_ptr(&DIF_MODE_NAMES[mode - 1]);       // read the PROGMEM name table entry (0-based index)
}

/**
 * Looks up the display name for a diffuser strip status id.
 *
 * @param status Strip status id to look up.
 * @returns The status's display name, or "UNKNOWN" if out of range.
 */
const char* getStripStatusName(uint8_t status) {                    // looks up a diffuser strip status's display name
    if (status > 10) return "UNKNOWN";                                 // out of range
    return (const char*)pgm_read_ptr(&DIF_STRIP_STATUS_NAMES[status]); // read the PROGMEM name table entry
}

/**
 * DIAG_HEALTH CAT_DIF - logs this module's full state: link config, live
 * status, parfum window, command relay, EE-backed settings, idle-pulse
 * state, usage-history counters, and the auto-on trigger log.
 *
 * @returns void — logs the DIF diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  link ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Port [%d] UDP timeout [%d] ms", DIF_UDP_PORT, DIF_UDP_TIMEOUT); // report port, UDP timeout
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Status poll [%d] s offline after [%d] missed idle poll [%d] s", DIF_STATUS_CHECK_S, DIF_MISSED_MAX, DIF_IDLE_CHECK_S); // report status poll, offline limit, idle poll
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Mode max [%d] effect count [%d] log slots [%d]", DIF_MODE_MAX, DIF_EFFECT_COUNT, DIF_LOG_INDEX_MAX); // report mode max, effect count, log slots

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Mode [%s] strip [%s]", getModeName(DIF::State.Mode), getStripStatusName(DIF::State.StripStatus)); // report mode, strip
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Last status [%lu] ms ago last request [%lu] ms ago", // report last status, last request
        TimeNow - DIF::State.LastStatusTime, TimeNow - DIF::State.LastRequestTime);
    {
        const uint8_t am = ActiveModeSetting();                        // which EE_DIF_MODE_* currently owns the diffuser, or 0xFF
        const char *src = (am == EE_DIF_MODE_TV) ? "TV" : (am == EE_DIF_MODE_MOTION) ? "MOTION" : // readable name of the active light source
            (am == EE_DIF_MODE_UDPRAW) ? "UDPRAW" : (am == EE_DIF_MODE_AMBIENT) ? "AMBIENT" : "NONE (idle)"; // remaining sources, or none
        APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Active source [%s]", src); // report active source
    }

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  parfum ===="); // section header
    if (DIF::State.ParfumMin > 0) {                                   // a parfum window is running
        APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Window [ON] remaining [%d] min", DIF::State.ParfumMin); // report parfum window with its remaining minutes
    } else {                                                          // no parfum window
        APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Window [OFF]"); // report no parfum window running
    }

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  command relay ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Cmd seq [%d] last ack result [%d] pending [%d] of [%d]", // report cmd seq, last ack result, pending of
        DIF::State.CmdSeq, DIF::State.CmdResult, DIF::State.PendingCount, DIF_PENDING_ACK_MAX);
    for (int i = 0; i < DIF::State.PendingCount && i < DIF_PENDING_ACK_MAX; i++) { // every command still waiting for its ack
        APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "  pending cmd seq [%d] -> app seq [%d]", DIF::State.PendingCmdSeq[i], DIF::State.PendingAppSeq[i]); // report one waiting command and who asked for it
    }

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  settings ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Effect [%s] brightness [%d] speed [%d] ms", // report effect, brightness, speed
        getEffectName(EE::Get(EE_DIF_EFFECT)), EE::Get(EE_DIF_BRIGHTNESS), EE::Get(EE_DIF_SPEED));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Mode TV [%s] motion [%s] UDPRAW [%s] ambient [%s]", // report mode TV, motion, UDPRAW, ambient
        getModeName(EE::Get(EE_DIF_MODE_TV)), getModeName(EE::Get(EE_DIF_MODE_MOTION)),
        getModeName(EE::Get(EE_DIF_MODE_UDPRAW)), getModeName(EE::Get(EE_DIF_MODE_AMBIENT)));

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  idle pulse ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Wait [%d] min on for [%d] min mode [%s]", // report wait, on for, mode
        EE::Get(EE_DIF_IDLE_WAIT_MIN), EE::Get(EE_DIF_IDLE_ON_MIN), getModeName(EE::Get(EE_DIF_IDLE_MODE)));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Timer reset [%lu] ms ago pulsing [%s]", // report idle timer age and whether a pulse is running
        TimeNow - DIF::State.IdleTimerReset, DIF::State.IdlePulseActive ? "ON" : "OFF");
    if (DIF::State.IdlePulseActive) {                                 // an idle pulse is running
        APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Pulse started [%lu] ms ago", TimeNow - DIF::State.IdlePulseStart); // report pulse started
    }

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  usage history ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Accumulated [%d] min average cycle [%d] min", DIF::State.UsageAccumMin, DIF::State.UsageAvgMin); // report accumulated, average cycle
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "Refill count (history) [%d] lifetime refills [%d]", DIF::State.UsageRefillCount, DIF::State.UsageTotalRefills); // report refill count (history), lifetime refills

    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "==== DIFFUSER  auto-on log ===="); // section header
    static const char* const TRIG_NAME[] = { "TV", "UDPRAW", "MOTION", "AMBIENT", "IDLE" }; // difTrigTV..difTrigIdle, kept in flash
    for (int i = 0; i < DIF_LOG_INDEX_MAX; i++) {                     // every entry of the auto-on log
        if (DIF::State.LOG[i].epoch == 0) continue;                   // never used, skip
        const uint32_t ep = DIF::State.LOG[i].epoch;                  // its timestamp
        APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIF", __func__, "[%s%d:%s%d:%s%d] [%s%d-%s%d-%d] by [%s] mode [%s] effect [%s]", // report one switch-on: when, by whom, mode and effect
            TIMEVAL(hour(ep)), TIMEVAL(minute(ep)), TIMEVAL(second(ep)),
            TIMEVAL(day(ep)), TIMEVAL(month(ep)), year(ep),
            (DIF::State.LOG[i].TriggerBy < 5) ? TRIG_NAME[DIF::State.LOG[i].TriggerBy] : "?",
            getModeName(DIF::State.LOG[i].Mode), getEffectName(DIF::State.LOG[i].Effect));
    }
}

} // namespace DIF
