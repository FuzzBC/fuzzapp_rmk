// File: Buzzer.cpp
// Description: buzzer confirmation detection. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's BUZZ namespace. See _rmk_docs/00_PLAN.md SS9 R4:
//              this is a 2-strike behavioural heuristic, not real tone discrimination -
//              kept exactly as production pending verification against real hardware.
// Author: FuzzBC
// Date: 2026-08-27
#include "Buzzer.h"                                                      // this module's own declarations
#include "Globals.h"                                                     // extern global buzzer/mode/power state
#include "Log.h"                                                         // LOG::logMsg()/vlogMsg macro
#include "ModeButton.h"                                                  // MODE::applyShutdown()/applyModeTargetAdvance()/etc.
#include "Strip.h"                                                       // STRIP::startOowAlert()
#include "Usage.h"                                                       // USAGE::finalizeRefillCycle()
#include "Wifi.h"                                                        // WIFI::wifiSequenceActive()
#include "ProtoLink.h"                                                   // PROTOLINK::cmdStatusQuery()
#include "../_rmk_Diffuser_DEF.h"                                        // compile-time constants (MODE_MAX, WATER_OUT_TIMEOUT_MS, ...)

namespace BUZZ {                                                      // buzzer listener module

/** Dispatch a completed burst: 1 beep = mode confirm, >1 = shutdown. */
/**
 * Dispatches a just-completed beep burst: during the WiFi calibration
 * sequence, a burst confirms a calibration step or detects the mirrored
 * shutdown; otherwise, one beep confirms a normal mode-press, and more
 * than one signals an unexpected or requested shutdown, with several
 * fallback behaviours (retry, out-of-water detection, parfum restart).
 *
 * @returns void.
 */
void buzzerFinalizeBurst() {                                          // dispatches a just-completed beep burst
    uint8_t n = g_buzBurst;                                              // number of beeps in the completed burst
    g_buzBurst = 0;                                                       // reset the burst counter for the next detection cycle

    if (WIFI::wifiSequenceActive()) {                                   // the post-connect calibration sequence is driving MODE presses
        if (n == 1 && g_modePending) {                                  // a single beep confirms the current calibration step
            g_modePending = false;                                       // the pending press has now been confirmed
            if (g_mode < MODE_MAX) g_mode++;                            // advance the tracked mode to match the confirmed physical step
            g_seqNextMs = millis() + WIFI_SEQ_MODE_GAP_MS;             // schedule the next calibration step after the required gap
            vlogMsg("SEQ", "burst %u beep(s) - step confirmed, now %s", n, MODE::modeName(g_mode)); // verbose-log the confirmed step
        } else if (n > 1) {                                              // multiple beeps during calibration signal the wrap-to-off shutdown
            LOG::logMsg("SEQ", "burst %u beep(s) - shutdown detected, mirror calibrated", n); // announce the calibration-completing shutdown
            g_modePending = false;                                       // no press remains pending
            MODE::applyShutdown();                                       // adopt the off state to match the detected physical shutdown
            g_seqPhase = SEQ_DONE;                                       // mark the calibration sequence complete
        } else {                                                          // a burst with no pending press to match - unexpected during calibration
            vlogMsg("SEQ", "burst %u beep(s) - unsolicited/unmapped, ignored", n); // verbose-log the ignored burst
        }
        return;                                                            // calibration-sequence handling is exclusive of the normal path below
    }

    vlogMsg("BUZZ", "burst %u beep(s)", n);                            // verbose-log every burst outside the calibration sequence
    if (n == 1) {                                                         // single beep - normal mode-press confirmation
        if (g_modePending) MODE::applyModeTargetAdvance();             // a press was pending - advance the mode and continue any target sequence
        else               vlogMsg("BUZZ", "unsolicited beep");       // no press was pending - log the stray beep
    } else if (n > 1) {                                                  // multiple beeps - a shutdown occurred (requested or unexpected)
        bool commanded = g_shutdownCmdPending;                         // whether this device explicitly requested the shutdown
        g_shutdownCmdPending = false;                                  // the shutdown request (if any) has now been resolved
        bool wasFast = !commanded && g_powered && (millis() - g_powerOnMs) < WATER_OUT_TIMEOUT_MS; // an uncommanded shutdown too soon after power-on suggests out-of-water

        bool wasModeTarget    = g_modeTargetActive;                    // whether a mode-target sequence was in progress
        bool targetWasM0      = (g_modeTarget == 0);                   // whether that sequence's real target was shutdown itself
        bool expectedPassThru = wasModeTarget && !targetWasM0 && g_modeTargetWraps; // whether this OFF is an expected forced wrap-through, not the real destination
        if (wasModeTarget && !expectedPassThru) g_modeTargetActive = false; // a genuine (non-pass-through) shutdown ends any in-progress sequence

        MODE::applyShutdown();                                          // adopt the off state to match the detected physical shutdown

        if (expectedPassThru) {                                          // this OFF was just a forced step on the way to a lower target mode
            g_modePending = false;                                       // the pass-through press has been confirmed
            MODE::continueModeTarget();                                 // continue driving toward the real target mode
        }

        if (!expectedPassThru) {                                         // this is a real shutdown, not a pass-through step
            MODE::sendPendingStatusReply(UDP_STATUS_AFTER_SHUTDOWN);  // satisfy any deferred reply waiting on shutdown completion
        }

        if (commanded) {                                                  // this device explicitly requested the shutdown
            LOG::logMsg("MODE", "shutdown confirmed");                // announce the confirmed, expected shutdown
            g_haveLastDn = false;                                       // no longer meaningful to auto-retry a deliberate shutdown
        } else if (expectedPassThru) {                                  // this was a pass-through step, already handled above
            vlogMsg("MODE", "passing through OFF, continuing to %s", MODE::modeName(g_modeTarget)); // verbose-log the pass-through continuation
        } else if (wasModeTarget && targetWasM0) {                     // an in-progress sequence's real target was shutdown itself
            LOG::logMsg("MODE", "shutdown complete");                 // announce the completed, expected shutdown
            g_haveLastDn = false;                                       // no longer meaningful to auto-retry a deliberate shutdown
        } else if (wasFast && !g_shutdownRetried && g_haveLastDn) {   // an unexpected fast shutdown, with a retry not yet attempted and settings to retry with
            g_shutdownRetried = true;                                  // consume the one-shot retry allowance
            LOG::logMsg("WATER", "unexpected shutdown - retrying %s with last settings", MODE::modeName(g_lastDnMode)); // announce the retry attempt
            MODE::cmdDiffuserOn(g_lastDnMode, g_lastDnPayload, true); // replay the last turn-on request, flagged as a water-retry
        } else if (wasFast) {                                            // a second fast shutdown in a row - genuinely out of water
            LOG::logMsg("WATER", "out of water - shut down again right after restart"); // announce the confirmed out-of-water condition
            g_outOfWater = true;                                        // record the out-of-water state
            USAGE::finalizeRefillCycle();                              // close out the usage-tracking cycle, since a refill is now needed
            if (g_parfumActive) {                                        // a parfum window was running when this happened
                g_parfumActive      = false;                            // deactivate the parfum window
                g_parfumSetMin      = 0;                                // clear its configured duration
                g_parfumPendingKind = PARFUM_PEND_NONE;                // clear any queued command behind it
                g_parfumHavePrevDn  = false;                            // clear any captured prior-mode restore state
                LOG::logMsg("PARFUM", "cancelled - out of water");   // announce the cancellation
            }
            STRIP::startOowAlert();                                     // start the visual out-of-water chase alert
            PROTOLINK::cmdStatusQuery();                                // proactively report the new out-of-water status
        } else if (g_parfumActive && g_haveLastDn && !g_modeTargetActive) { // an unexpected shutdown during an active parfum window, with settings to restart from
            LOG::logMsg("PARFUM", "unexpected shutdown - restarting, %u min remaining", (unsigned)g_parfumSetMin); // announce the automatic restart
            MODE::cmdDiffuserOn(g_lastDnMode, g_lastDnPayload);        // restart the diffuser with its last known settings
        } else {                                                          // none of the above cases apply - a plain unexplained shutdown
            LOG::logMsg("MODE", "unexpected shutdown");                // announce the unexplained shutdown
        }
    } else {                                                              // a burst with zero beeps somehow reached here
        vlogMsg("BUZZ", "unmapped burst");                             // verbose-log the unmapped case
    }
}

/**
 * Samples the buzzer's ADC line, updates the envelope-follower state, and
 * detects tone bursts (groups of beeps separated by brief silence).
 *
 * @returns void.
 */
void tickBuzzer() {                                                   // samples the buzzer's ADC line, updates the envelope-follower state, and detects tone bursts (groups of beeps separated by brief silence)
    int   raw = analogRead(BUZZER_PIN);                                 // raw ADC reading of the buzzer sense line
    int   dev = abs(raw - g_buzBaseline);                               // deviation from the calibrated resting baseline
    g_buzEnv  = max((float)dev, g_buzEnv * BUZZER_ENV_DECAY);         // envelope follower: track the peak, decaying over time

#ifdef DIF_DEBUG_BUZZER_RAW                                           // raw buzzer trace, only when built with it
    LOG::logMsg("BUZZ", "raw=%d dev=%d env=%.1f act=%d str=%u",     // optional raw-signal trace for buzzer debugging
              raw, dev, g_buzEnv, g_buzToneActive, g_buzQuiet);
#endif                                                                // end of the optional trace

    if (!g_buzToneActive && g_buzEnv > BUZZER_ON_THR) {                // envelope crossed the "tone on" threshold - a beep has started
        g_buzToneActive = true;                                         // mark a tone as currently active
        g_buzQuiet      = 0;                                            // reset the consecutive-quiet-sample counter
    }
    if (g_buzToneActive) {                                               // a tone is currently considered active
        g_buzQuiet = (dev < BUZZER_OFF_THR) ? g_buzQuiet + 1 : 0;     // count consecutive quiet samples, reset on any loud sample
        if (g_buzQuiet >= BUZZER_QUIET_CONF) {                        // enough consecutive quiet samples to confirm the tone ended
            g_buzToneActive = false;                                   // the tone is no longer active
            g_buzQuiet      = 0;                                       // reset the quiet-sample counter
            g_buzEnv        = dev;                                     // reset the envelope to the current (quiet) deviation
            g_buzTotalCount++;                                         // count this beep toward the lifetime total
            g_buzBurst++;                                               // count this beep toward the current burst
            g_buzLastEndMs  = millis();                                // record when this beep ended, for burst-gap timing
        }
    }
    if (g_buzBurst > 0 && !g_buzToneActive &&                         // a burst has at least one beep, no tone is currently active,
        (millis() - g_buzLastEndMs) > BUZZER_BURST_GAP_MS) {         // and enough silence has passed to consider the burst finished
        buzzerFinalizeBurst();                                         // dispatch the completed burst
    }
}

} // namespace BUZZ
