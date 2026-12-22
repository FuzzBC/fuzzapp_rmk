// File: ModeButton.cpp
// Description: virtual MODE button state machine. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's MODE namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include "ModeButton.h"                                                 // this module's own declarations
#include "Globals.h"                                                    // extern global mode/power/timing state
#include "Log.h"                                                        // LOG::logMsg()/vlogMsg macro
#include "Strip.h"                                                      // STRIP::stripOff()/applyDnPayload()
#include "Wifi.h"                                                       // WIFI::wifiSequenceActive()
#include "ProtoLink.h"                                                  // PROTOLINK::cmdStatusQuery()
#include "../_rmk_Diffuser_DEF.h"                                       // compile-time constants (MODE_MAX, BTN_SHORT_MS, ...)

namespace MODE {                                                      // MODE button driver module

/**
 * Advances the virtual mode one step: powers on at mode 1 if currently
 * off, increments toward MODE_MAX if already powered, or shuts down if
 * already at the maximum mode - mirroring the physical MODE button's
 * forward-only, wrap-through-OFF stepping behaviour.
 *
 * @returns void.
 */
void applyModeAdvance() {                                             // advances the virtual mode one step
    g_modePending = false;                                              // this press has now been accounted for
    if (!g_powered) {                                                    // currently off - a press powers on at mode 1
        g_powered    = true; g_mode = 1;                              // adopt the powered-on state at mode 1
        g_powerOnMs  = millis();                                        // start the power-on clock
        g_outOfWater = false;                                           // a fresh power-on clears any prior out-of-water state
        // g_shutdownRetried is NOT touched here - this path also fires mid-retry
        // (Buzzer's auto-restart steps mode 0->N through this same function),
        // so clearing it here would re-arm the one-shot retry before the retry
        // proved itself, causing an endless retry loop instead of one retry.
        // Only re-armed by cmdDiffuserOn() on a genuine new start.
    } else if (g_mode < MODE_MAX) {                                    // powered on, and not yet at the highest mode
        g_mode++;                                                        // advance to the next mode
    } else {                                                              // powered on and already at the highest mode - next press shuts down
        applyShutdown();                                                 // transition to the off state
        LOG::logMsg("MODE", "-> OFF");                                // announce the shutdown
    }
}

/**
 * Advances the mode one step, then continues progress toward any active
 * mode-target sequence.
 *
 * @returns void.
 */
void applyModeTargetAdvance() {                                       // advances the mode one step, then continues progress toward any active mode-target sequence
    applyModeAdvance();                                                  // apply the single forward step
    continueModeTarget();                                                // continue driving toward the target, if one is active
}

/** Only actually blanks the strip when OFF is the real destination - an
    out-of-water shutdown, or a direct Df/M0 request. If a mode-target chain
    is still active and aiming for a real mode (1..MODE_MAX), this is just
    the forced pass-through the physical MODE button takes on its way to a
    lower-numbered mode (hardware only ever advances forward, wrapping
    through OFF) - continueModeTarget() steps on immediately after. */
/**
 * Sets the powered-off state, blanking the strip unless this is merely a
 * forced pass-through OFF on the way to a lower-numbered target mode.
 *
 * @returns void.
 */
void applyShutdown() {                                                // sets the powered-off state, blanking the strip unless this is merely a forced pass-through OFF on the way to a lower-numbered target mode
    g_powered     = false;                                              // adopt the powered-off state
    g_mode        = 0;                                                  // mode 0 represents off
    g_modePending = false;                                              // no press is pending once shut down
    bool passingThrough = g_modeTargetActive && g_modeTargetWraps && !g_outOfWater; // true if this OFF is just a forced wrap step, not the real destination
    if (passingThrough) {                                             // a real mode is still the actual target - this OFF is only a step
        g_modeTargetWraps = false;                                    // the one expected OFF has been used up, a later one is a real shutdown
        return;                                                       // leave the strip lit, the sequence goes on
    }
    STRIP::stripOff();                                                  // this is a genuine shutdown - blank the strip
    if (g_oowAlertActive) { g_oowAlertActive = false; LOG::logMsg("WATER", "out-of-water alert stopped (shutdown)"); } // stop any active out-of-water alert
}

/**
 * Clears the deferred UDP status-reply flag, cancelling any pending reply.
 *
 * @returns void.
 */
void clearPendingStatusReply() {                                      // clears the deferred UDP status-reply flag, cancelling any pending reply
    g_udpStatusReplyMode = UDP_STATUS_NONE;                            // no deferred reply is pending any more
    g_udpDeferredIP      = IPAddress(0, 0, 0, 0);                      // forget who the deferred reply was owed to
}

/**
 * Arms the deferred UDP status reply and remembers who asked for it, so the
 * reply still reaches that device if another one talks to us meanwhile.
 *
 * @param mode Which completion the reply waits for.
 * @returns void.
 */
void armStatusReply(UdpStatusReplyMode mode) {                        // arms the deferred UDP status reply and remembers who asked for it, so the reply still reaches that device if another one talks to us meanwhile
    g_udpStatusReplyMode = mode;                                      // remember which event releases the reply
    g_udpDeferredIP      = g_udpSenderIP;                             // remember which device is owed the reply
}

// A turn-on that arrives while a shutdown is still running waits here and
// runs right after it. Example: Ambilight stops while the TV is on - the
// SmartTV sends the shutdown and, about 1.4 s later, the turn-on for the TV.
static bool      s_onWaiting = false;                                 // true while such a turn-on waits
static uint8_t   s_onMode    = 1;                                     // the mode it asked for
static DnPayload s_onPayload = {};                                    // the strip payload it asked for

/** DIFFUSER_TURN_ON - apply strip payload p immediately, drive MODE to
    target m in parallel. m must be 1..MODE_MAX (M0/off is invalid here -
    use the shutdown opcode instead). */
/**
 * Handles the DIFFUSER_TURN_ON opcode: applies the strip payload
 * immediately and drives the mode toward the requested target in parallel.
 *
 * @param m Target mode, 1..MODE_MAX (0/off is invalid here - use the shutdown opcode instead).
 * @param p Decoded strip payload (colours/effect/brightness/speed) to apply.
 * @param isWaterRetry True if this call is an automatic retry after an out-of-water condition, false for a genuine new request.
 * @returns True if the request was accepted (mode change started or already at target); false if rejected.
 */
bool cmdDiffuserOn(uint8_t m, const DnPayload &p, bool isWaterRetry) { // handles the DIFFUSER_TURN_ON opcode
    if (WIFI::wifiSequenceActive()) { LOG::logMsg("UDP_R", "turn-on request ignored - WiFi self-test sequence active"); return false; } // reject while the WiFi calibration sequence owns the MODE pin
    if (g_shutdownCmdPending && m >= 1 && m <= MODE_MAX) {            // the shutdown must finish first, a press now would cut it short
        s_onWaiting = true;                                           // run this request afterwards, see tickWaitingOn()
        s_onMode    = m;                                              // keep its mode, the newest request wins
        s_onPayload = p;                                              // keep its strip payload
        LOG::logMsg("UDP_R", "turn-on request waits - shutdown in progress"); // announce the wait
        return true;                                                  // accepted, only later
    }
    if (!isWaterRetry) {                                              // a genuine new request, not an automatic retry
        g_shutdownRetried = false;                                     // re-arm the one-shot out-of-water auto-retry for this fresh start
    }
    if (g_outOfWater) {                                                  // currently flagged as out of water
        LOG::logMsg("WATER", "turn-on request received - clearing out-of-water, retrying normal start"); // announce the recovery attempt
        if (g_oowAlertActive) { g_oowAlertActive = false; LOG::logMsg("WATER", "out-of-water alert stopped (retrying)"); } // stop the chase alert, since a fresh attempt is starting
        g_outOfWater = false;                                           // clear the out-of-water flag to allow a normal start
    }
    if (m == 0 || m > MODE_MAX) { LOG::logMsg("UDP_R", "turn-on request rejected - mode %u is invalid (must be 1-%u)", m, MODE_MAX); return false; } // reject an out-of-range or off target

    s_onWaiting     = false;                                          // this request replaces one that was still waiting
    g_lastDnMode    = m;                                                // remember this request's target mode
    g_lastDnPayload = p;                                                // remember this request's strip payload, for auto-retry replay
    g_haveLastDn    = true;                                             // record that a valid last-Dn payload now exists

    STRIP::applyDnPayload(p);                                          // apply the strip payload immediately, regardless of mode-change timing

    if (g_powered && g_mode == m && !g_modePending && !g_modeTargetActive) { // at the requested mode and not on the way to another one
        PROTOLINK::cmdStatusQuery();                                   // reply with current status right away - no mode change needed
        return true;                                                     // request accepted, nothing more to do
    }

    armStatusReply(UDP_STATUS_AFTER_TARGET);                          // arrange to reply once the mode-target sequence completes
    bool accepted = cmdModeTarget(m);                                  // start (or continue) driving the mode toward the target
    if (!accepted) clearPendingStatusReply();                         // the mode-target request was rejected - cancel the deferred reply
    return accepted;                                                    // report whether the mode-change request was accepted
}

/**
 * Requests a mode change (or shutdown, for target 0), starting the
 * physical button-press sequence needed to reach it.
 *
 * @param t Target mode, 0 (shutdown) through MODE_MAX.
 * @returns True if the request was accepted; false if rejected (invalid target, or WiFi sequence active).
 */
bool cmdModeTarget(uint8_t t) {                                       // requests a mode change (or shutdown, for target 0), starting the physical button-press sequence needed to reach it
    if (WIFI::wifiSequenceActive())  { LOG::logMsg("MODE", "mode change ignored - WiFi self-test sequence active"); return false; } // reject while the WiFi calibration sequence owns the MODE pin
    if (t > MODE_MAX)         { LOG::logMsg("MODE", "mode %u rejected - out of range (0-%u)", t, MODE_MAX); return false; } // reject an out-of-range target
    if (t == 0) s_onWaiting = false;                                  // a newer shutdown cancels a turn-on that is still waiting
    if (g_shutdownCmdPending) {                                         // a shutdown long-press is still in flight, awaiting its beeps (or timeout)
        // A second press now would shorten/overwrite the 2 s long-press release
        // time and cancel the shutdown, or toggle the diffuser back on.
        if (t == 0) { vlogMsg("MODE", "shutdown already in progress"); return true; } // same request again - already being handled
        LOG::logMsg("MODE", "mode %u rejected - shutdown in progress", t); return false; // anything else must wait for the shutdown to resolve
    }
    if (t == 0) {                                                     // target 0 means shutdown
        const bool pressInFlight = g_modePending;                     // a short press may be about to change the real mode
        g_modeTargetActive = false;                                   // drop any running sequence, its next press would cut the long-press short
        g_modePending      = false;                                   // the shutdown makes that press's confirmation irrelevant
        if (g_parfumActive) {                                            // a parfum window is running - cancel it on shutdown
            g_parfumActive      = false;                                // deactivate the parfum window
            g_parfumSetMin      = 0;                                    // clear its configured duration
            g_parfumPendingKind = PARFUM_PEND_NONE;                    // clear any queued command behind it
            g_parfumHavePrevDn  = false;                                // clear any captured prior-mode restore state
            LOG::logMsg("PARFUM", "cancelled - switched off");        // announce the cancellation
        }
        if (g_oowAlertActive) {                                          // an out-of-water alert is currently active
            g_oowAlertActive = false;                                   // stop it - shutting down supersedes the alert
            LOG::logMsg("WATER", "out-of-water alert stopped (switched off)"); // announce the stop
        }
        STRIP::stripOff();                                              // blank the strip immediately for the shutdown
        g_modeTargetWraps = false;                                     // a direct shutdown request is never a wrap-through pass
        if (!g_powered && !pressInFlight) {                           // really off - an unconfirmed power-on press still needs the long-press
            vlogMsg("MODE", "already off");                           // verbose-log the no-op
            sendPendingStatusReply(UDP_STATUS_AFTER_SHUTDOWN);         // still satisfy any deferred reply expecting shutdown completion
            return true;                                                 // request accepted (trivially satisfied)
        }
        LOG::logMsg("MODE", "shutdown requested (long-press)");      // announce the real shutdown request
        g_shutdownCmdPending = true;                                   // record that a shutdown press is now in flight
        pulseModeRaw(BTN_LONG_MS);                                     // drive the long-press duration that triggers hardware shutdown
        return true;                                                     // request accepted
    }
    if (g_powered && g_mode == t && !g_modePending) {                 // at the requested mode with no press in flight
        g_modeTargetActive = false;                                   // cancel any sequence that was heading elsewhere
        vlogMsg("MODE", "already %s", modeName(t));                  // verbose-log the no-op
        sendPendingStatusReply(UDP_STATUS_AFTER_TARGET);              // still satisfy any deferred reply expecting this target
        return true;                                                     // request accepted (trivially satisfied)
    }
    g_modeTarget       = t;                                             // record the desired target mode
    g_modeTargetActive = true;                                         // mark a mode-target sequence as now active
    // Hardware only ever steps MODE forward, wrapping through OFF - a wrap
    // is only needed when the target is numerically lower than where we are
    // now. An ascending target reaches it directly, never touching OFF, so
    // a shutdown mid-ascending-sequence is a real drop, not a step.
    // A press already in flight counts as done: compare against the mode it
    // lands on, or an M1->M2 press would make a new M1 target look ascending.
    const uint8_t from   = g_powered ? g_mode : 0;                    // confirmed mode, 0 when off
    const bool pressWraps = g_modePending && from >= MODE_MAX;        // the press in flight itself passes through OFF
    const uint8_t pos    = !g_modePending ? from : (pressWraps ? 0 : from + 1); // mode once that press is confirmed
    g_modeTargetWraps = pressWraps || (pos > 0 && t < pos);           // true only if an OFF step is expected on the way
    LOG::logMsg("MODE", "%s -> %s", modeName(g_mode), modeName(t));   // announce the planned transition
    continueModeTarget();                                              // begin driving the first step of the sequence
    return true;                                                        // request accepted
}

/**
 * Presses the button (or finishes the sequence) once the target mode is
 * reached - drives one step of an active mode-target sequence per call.
 *
 * @returns void.
 */
void continueModeTarget() {                                           // presses the button (or finishes the sequence) once the target mode is reached
    if (!g_modeTargetActive || g_modePending) return;                  // no sequence active, or a press is already in flight - nothing to do
    if (g_mode == g_modeTarget) {                                      // the target mode has now been reached
        g_modeTargetActive = false;                                     // the sequence is complete
        LOG::logMsg("MODE", "now %s", modeName(g_mode));             // announce arrival at the target mode
        sendPendingStatusReply(UDP_STATUS_AFTER_TARGET);              // satisfy any deferred reply waiting on this
        return;                                                          // done - no further press needed
    }
    pulseModeShort();                                                   // press the button once toward the target
    g_modePending  = true;                                              // mark a press as now in flight, awaiting buzzer confirmation
    g_modePendMs   = millis();                                          // record when this press started, for the confirm timeout
}

/**
 * Looks up a mode's display name by index.
 *
 * @param m Mode index, 0 (off) through MODE_MAX.
 * @returns The mode's display name, or "?" if out of range.
 */
const char* modeName(uint8_t m) {                                     // looks up a mode's display name by index
    if (m == 0) return "OFF";                                          // mode 0 is always "OFF"
    if (m <= MODE_MAX) return MODE_NAMES[m - 1];                      // valid mode - look up its name (1-based to 0-based)
    return "?";                                                         // out of range - unknown
}

/**
 * Drives the MODE pin low for a given duration, simulating a button press.
 *
 * @param dur Duration to hold the pin low, in milliseconds.
 * @returns void.
 */
void pulseModeRaw(unsigned long dur) {                                // drives the MODE pin low for a given duration, simulating a button press
    pinMode(MODE_PIN, OUTPUT);                                          // switch the pin to output to drive it
    digitalWrite(MODE_PIN, LOW);                                       // pull the pin low, simulating the button being pressed
    g_modeReleaseMs  = millis() + dur;                                 // record when the pin should be released
    g_modePinPending = true;                                            // mark the release as pending, for tickPinRelease() to act on
}

/**
 * Drives the MODE pin low for a short (normal-press) duration.
 *
 * @returns void.
 */
void pulseModeShort() {                                               // drives the MODE pin low for a short (normal-press) duration
    pulseModeRaw(BTN_SHORT_MS);                                       // same press sequence, held for the short-press duration
}

/**
 * Sends the deferred UDP status reply if the given mode matches the pending one.
 *
 * @param mode The reply mode this caller expects to be pending.
 * @returns void.
 */
void sendPendingStatusReply(UdpStatusReplyMode mode) {                // sends the deferred UDP status reply if the given mode matches the pending one
    if (g_udpStatusReplyMode != mode) return;                          // a different (or no) reply is pending - not this caller's to send
    IPAddress savedIP = g_udpSenderIP;                                  // current reply target (whoever sent last)
    if (!(g_udpDeferredIP == IPAddress(0, 0, 0, 0))) g_udpSenderIP = g_udpDeferredIP; // reply to the device that actually made the request
    clearPendingStatusReply();                                          // consume the pending flag before sending, to avoid double-sends
    PROTOLINK::cmdStatusQuery();                                       // send the deferred status reply now
    g_udpSenderIP = savedIP;                                            // restore the normal reply target
}

/**
 * Detects a pending mode-press that never received its buzzer confirmation
 * within the timeout window, and cancels the sequence if so.
 *
 * @returns void.
 */
void tickModeTimeout() {                                              // detects a pending mode-press that never received its buzzer confirmation within the timeout window, and cancels the sequence if so
    if (g_modePending && (millis() - g_modePendMs) > MODE_CONFIRM_MS) { // a press is pending and has exceeded the confirm timeout
        g_modePending      = false;                                     // the press is no longer considered in flight
        g_modeTargetActive = false;                                     // abandon the mode-target sequence - it can't be trusted to complete
        g_modeTargetWraps  = false;                                     // clear the wrap flag along with the abandoned sequence
        LOG::logMsg("MODE", "pending press TIMED OUT - no buzzer confirm"); // announce the timeout
        sendPendingStatusReply(UDP_STATUS_AFTER_TARGET);               // satisfy either deferred-reply kind that might be waiting
        sendPendingStatusReply(UDP_STATUS_AFTER_SHUTDOWN);             // (only one, if either, will actually match and send)
    }
    // A shutdown long-press has no g_modePending, so it had no timeout at all: a
    // missed shutdown beep left g_shutdownCmdPending stuck true forever (mirror
    // still "powered", later unexpected shutdowns misread as commanded, out-of-
    // water detection/retry disabled, all new modes rejected). The long-press
    // itself guarantees the diffuser is OFF, so adopt that, same as the
    // calibration fallback in Wifi.cpp.
    if (g_shutdownCmdPending && !g_modePinPending &&
        (long)(millis() - (g_modeReleaseMs + MODE_CONFIRM_MS)) > 0) { // press released and the confirm window has passed with no shutdown beeps
        g_shutdownCmdPending = false;                                  // no longer waiting
        g_modeTargetActive   = false;                                  // abandon any sequence that was riding on this
        g_modeTargetWraps    = false;                                  // clear its wrap flag
        applyShutdown();                                                // adopt OFF - the long-press guarantees it
        g_haveLastDn = false;                                           // deliberate shutdown - nothing to auto-retry
        LOG::logMsg("MODE", "shutdown beep TIMED OUT - assuming OFF");  // announce the assumption
        sendPendingStatusReply(UDP_STATUS_AFTER_SHUTDOWN);             // satisfy any deferred reply waiting on shutdown completion
    }
}

/**
 * Runs a turn-on that had to wait for a shutdown, once the shutdown is
 * confirmed (or timed out) and the button has been free for a moment.
 *
 * @returns void.
 */
void tickWaitingOn() {                                                // starts a turn-on that waited for a shutdown to finish
    if (!s_onWaiting || g_shutdownCmdPending || g_modePinPending) return; // nothing waits, or the shutdown is still running
    if ((long)(millis() - (g_modeReleaseMs + ON_AFTER_OFF_MS)) < 0) return; // let the button rest first, safe across the millis() restart
    s_onWaiting = false;                                              // the request is used up
    LOG::logMsg("UDP_R", "shutdown finished - running the waiting turn-on"); // announce the delayed start
    cmdDiffuserOn(s_onMode, s_onPayload);                             // switch on as requested
}

/**
 * Releases the MODE pin back to input mode once its hold duration has elapsed.
 *
 * @returns void.
 */
void tickPinRelease() {                                               // releases the MODE pin back to input mode once its hold duration has elapsed
    if (!g_modePinPending) return;                                    // the pin is not being held - nothing to release
    if ((long)(millis() - g_modeReleaseMs) < 0) return;               // hold time not reached yet (safe across millis() rollover)
    pinMode(MODE_PIN, INPUT);                                         // release the button by returning the pin to Hi-Z
    g_modePinPending = false;                                         // the press is finished
}

} // namespace MODE
