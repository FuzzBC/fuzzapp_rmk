// File: Parfum.cpp
// Description: timed insist dispense mode. Ported from _FuZzAPP_Diffuser.ino's
//              PARFUM namespace. See _rmk_docs/00_PLAN.md SS9 R3: the original header
//              claimed the requested mode (E) is always coerced to 10 SEC - that coercion
//              never existed in the actual code. This port preserves the REAL (uncoerced)
//              behaviour and drops the false claim from the comments; PARFUM_DIF_MODE/E
//              are honoured as requested.
// Author: FuzzBC
// Date: 2026-08-27
#include "Parfum.h"                                                     // this module's own declarations
#include "Globals.h"                                                    // extern global parfum/mode state
#include "Log.h"                                                        // LOG::logMsg()
#include "ModeButton.h"                                                 // MODE::cmdDiffuserOn()/cmdModeTarget()/modeName()
#include "Strip.h"                                                      // STRIP::startParfumBreathe()

namespace PARFUM {                                                    // parfum window module

/**
 * Computes the minutes remaining in the active parfum window.
 *
 * @returns Minutes remaining (rounded up, minimum 1 while active), or 0 if no window is active.
 */
uint16_t parfumRemainingMin() {                                       // computes the minutes remaining in the active parfum window
    if (!g_parfumActive) return 0;                                     // no window active - nothing remaining
    long remMs = (long)(g_parfumEndMs - millis());                    // signed remaining milliseconds (may be negative right at expiry)
    if (remMs <= 0) return 1;                                          // essentially expired but not yet ticked - report 1 minute, not 0
    return (uint16_t)((remMs + (long)PARFUM_UNIT_MS - 1L) / (long)PARFUM_UNIT_MS); // round up to whole units (minutes, or seconds in test builds)
}

/**
 * @param minutes Duration, clamped to 1..PARFUM_MAX_MIN.
 * @param mode Requested diffuser mode (M1 CONT or M2 10 SEC). Honoured as
 *        requested - see this file's header comment, this is NOT coerced to
 *        a fixed run mode despite what the original firmware's comments claimed.
 *
 * Drives MODE via the normal cmdDiffuserOn() path with a violet PULSE seed
 * payload - latched as lastDn, so an unsolicited-shutdown auto-restart
 * (which re-sends g_lastDnPayload directly, bypassing this function) still
 * has a valid visual cue to fall back on. The live cue then switches to the
 * random-colour breathe effect via STRIP::startParfumBreathe().
 */
/**
 * Starts a timed "insist" parfum dispense window.
 *
 * @param minutes Requested duration, clamped to 1..PARFUM_MAX_MIN.
 * @param mode Requested diffuser mode (M1 CONT or M2 10 SEC), honoured as requested (not coerced).
 * @returns True if the window was started successfully; false if the underlying mode change was rejected.
 */
bool parfumStart(uint16_t minutes, uint8_t mode) {                    // starts a timed "insist" parfum dispense window
    if (minutes < 1)              minutes = 1;                        // floor-clamp to the minimum valid duration
    if (minutes > PARFUM_MAX_MIN) minutes = PARFUM_MAX_MIN;          // ceiling-clamp to the maximum valid duration

    if (!g_parfumActive) {                                             // this is a genuinely new window, not an extension of a running one
        g_parfumHavePrevDn  = g_haveLastDn;                          // snapshot whether a prior mode/payload exists to revert to
        g_parfumPrevMode    = g_lastDnMode;                          // snapshot the prior mode
        g_parfumPrevPayload = g_lastDnPayload;                       // snapshot the prior strip payload
    }

    DnPayload p{};                                                       // build the parfum cue's seed payload
    p.dual       = false;                                              // the parfum cue is always single-colour
    p.effect     = PARFUM_EFFECT;                                     // fallback strip effect (PULSE) - seed colour only, see startParfumBreathe()
    p.brightness = PARFUM_BRIGHTNESS;                                 // fixed full brightness for the cue
    p.speedMs    = STRIP_EFFECT_TICK_MS;                              // default animation speed for the cue
    p.r1 = PARFUM_COLOR_R; p.g1 = PARFUM_COLOR_G; p.b1 = PARFUM_COLOR_B; // fixed violet primary colour
    // Colour duplicated into r2/g2/b2 on purpose - STRIP::applyDnPayload()
    // swaps the bases and non-dual animated effects read g_effectBase1 for
    // every LED. A single-colour payload with r2/g2/b2 left at zero would
    // pulse black. Filling both slots renders correctly whichever base the
    // effect frame picks.
    p.r2 = PARFUM_COLOR_R; p.g2 = PARFUM_COLOR_G; p.b2 = PARFUM_COLOR_B; // secondary colour duplicated, for the reason noted above

    g_parfumActive      = true;                                        // mark the parfum window as now active
    g_parfumSetMin      = minutes;                                     // remember the configured duration
    g_parfumEndMs       = millis() + (unsigned long)minutes * PARFUM_UNIT_MS; // compute the absolute expiry time
    g_parfumPendingKind = PARFUM_PEND_NONE;                          // no command is queued behind this fresh window yet

    LOG::logMsg("PARFUM", "started - %u min, mode %s",              // announce the started window
              minutes, MODE::modeName(mode));

    if (!MODE::cmdDiffuserOn(mode, p)) {                              // the underlying mode-change request was rejected
        g_parfumActive = false;                                        // roll back the window - it never actually started
        g_parfumSetMin = 0;                                            // clear the configured duration along with it
        LOG::logMsg("PARFUM", "start rejected - window cancelled"); // announce the failed start
        return false;                                                   // report the failure
    }
    STRIP::startParfumBreathe();                                      // switch the live visual cue to the random-colour breathe effect
    return true;                                                        // window started successfully
}

/**
 * @param naturalExpiry true only from tickParfum(). Resolution order on
 *        natural expiry: (1) a turn-on queued while parfum insisted wins,
 *        if still valid; (2) else a queued shutdown always wins - an
 *        explicit off request must never be overridden by the pre-parfum
 *        revert; (3) else, with nothing queued, the mode/colour/effect
 *        active right before this window started, if still valid;
 *        (4) else shut down. Manual stops always shut down and drop both
 *        the queue and the snapshot.
 */
/**
 * Stops the active parfum window, applying any queued command or reverting
 * to the prior mode, per the resolution order documented above; or shuts
 * down if nothing else applies.
 *
 * @param reason Human-readable reason string, for logging.
 * @param naturalExpiry True if this stop is the timer expiring naturally (enables queued/prior-mode resolution); false for a manual/explicit stop (always shuts down).
 * @returns True if the resulting state change succeeded; false if the fallback shutdown request was itself rejected.
 */
bool parfumStop(const char *reason, bool naturalExpiry) {             // stops the active parfum window, applying any queued command or reverting to the prior mode, per the resolution order documented above
    if (!g_parfumActive) return true;                                  // no window active - nothing to stop, trivially successful
    g_parfumActive = false;                                            // deactivate the window
    g_parfumSetMin = 0;                                                // clear its configured duration
    LOG::logMsg("PARFUM", "stopped (%s)", reason);                   // announce the stop and its reason

    ParfumPendingKind pending = g_parfumPendingKind;                 // snapshot whatever command was queued behind this window
    g_parfumPendingKind = PARFUM_PEND_NONE;                          // clear the queue - it's being resolved now, one way or another

    if (naturalExpiry && pending == PARFUM_PEND_ON) {                // natural expiry, and a turn-on command was queued - it wins
        uint8_t   m = g_parfumPendingMode;                            // the queued target mode
        DnPayload p = g_parfumPendingPayload;                        // the queued strip payload
        LOG::logMsg("PARFUM", "applying queued mode change: %s", MODE::modeName(m)); // announce applying the queued command
        if (MODE::cmdDiffuserOn(m, p)) return true;                  // apply it - if it succeeds, nothing further to do
        LOG::logMsg("PARFUM", "queued mode change no longer valid - shutting down instead"); // the queued command turned out invalid - fall through to shutdown
    } else if (naturalExpiry && pending == PARFUM_PEND_NONE && g_parfumHavePrevDn) { // natural expiry, nothing queued, but a prior mode was captured
        uint8_t   m = g_parfumPrevMode;                                // the mode active right before the parfum window started
        DnPayload p = g_parfumPrevPayload;                            // the strip payload active right before the parfum window started
        g_parfumHavePrevDn = false;                                    // consume the snapshot - it's being applied now
        LOG::logMsg("PARFUM", "nothing queued - reverting to previous mode: %s", MODE::modeName(m)); // announce the revert
        if (MODE::cmdDiffuserOn(m, p)) return true;                  // apply it - if it succeeds, nothing further to do
        LOG::logMsg("PARFUM", "previous mode no longer valid - shutting down instead"); // the previous mode turned out invalid - fall through to shutdown
    }
    g_parfumHavePrevDn = false;                                        // whatever path led here, the snapshot is no longer needed

    MODE::armStatusReply(UDP_STATUS_AFTER_SHUTDOWN);                  // arrange to reply once the fallback shutdown completes
    bool ok = MODE::cmdModeTarget(0);                                 // request the fallback shutdown
    if (!ok) MODE::clearPendingStatusReply();                        // the shutdown request itself was rejected - cancel the deferred reply
    return ok;                                                          // report whether the fallback shutdown request was accepted
}

/**
 * Timed tick checking the parfum timer for expiry and triggering a natural stop.
 *
 * @returns void.
 */
void tickParfum() {                                                   // timed tick checking the parfum timer for expiry and triggering a natural stop
    if (!g_parfumActive) return;                                       // no window active - nothing to check
    if ((long)(millis() - g_parfumEndMs) < 0) return;                // not yet expired
    parfumStop("timer expired", true);                                // expired - stop naturally, applying the resolution order above
}

} // namespace PARFUM
