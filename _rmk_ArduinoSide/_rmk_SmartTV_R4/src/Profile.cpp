/**
 * File:        Profile.cpp
 * Description: On-demand per-loop-phase timing profiler. Owns a 60s
 *              recording window (Arm/Tick/report) that accumulates
 *              min/avg/max microsecond timing per named phase
 *              (Record()), reported to Serial/Telnet only - never sent
 *              to the app over UDP/MQTT telemetry.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Profile.h"                                                 // this file's own declarations
#include "Globals.h"                                                 // shared board state
#include "Debug.h"                                                   // Debug::log()

namespace PROFILE {                                                  // per-loop-phase timing profiler namespace

const char* const REASON_UDPRAW  = "UDPRAW";                         // Arm() reason: ambilight streaming
const char* const REASON_MOTION  = "MOTION";                         // Arm() reason: motion event
const char* const REASON_TV_ON   = "TV_ON";                          // Arm() reason: TV turned on
const char* const REASON_APP_MSG = "APP_MSG";                        // Arm() reason: app-requested profiling

static const char* const PHASE_NAME[PH_COUNT] = {                    // display name per Phase enum value, index-parallel
    "SerialLiveness", "APP::Loop", "DIF::Loop", "DIF::TickAsyncSend", "MQTT::Loop", // phases 0-4
    "SCHED::RunTasks", "UDPRAW::Loop", "TV::Status", "TELNET::Loop", "MOTION::Status", // phases 5-9
    "LED::Refresh", "APP::TickColorSync",                             // phases 10-11
};

struct PhaseStats {                                                   // running timing stats for one phase
    uint32_t count;                                                    // number of samples recorded
    uint32_t sumUs;                                                    // sum of all sample durations, microseconds
    uint32_t minUs;                                                    // minimum sample duration seen, microseconds
    uint32_t maxUs;                                                    // maximum sample duration seen, microseconds
};

static bool       s_armed  = false;                                  // true while a recording window is active
static const char *s_reason = nullptr;                               // the reason string passed to the active Arm() call
static uint32_t   s_startMs = 0;                                     // millis() timestamp the active window started
static PhaseStats s_stats[PH_COUNT];                                 // per-phase running stats for the active window

/**
 * Zeroes all per-phase timing stat counters, resetting minUs to the
 * maximum possible value so the first real sample always sets it.
 *
 * @returns void — resets every phase's stats as a side effect.
 */
static void resetStats() {                                          // zeroes all per-phase timing stat counters
    for (int i = 0; i < PH_COUNT; i++) {                              // walk every tracked phase
        s_stats[i].count = 0;                                          // reset the sample count
        s_stats[i].sumUs = 0;                                          // reset the running sum
        s_stats[i].minUs = 0xFFFFFFFFUL;                               // reset to the maximum, so any real sample beats it
        s_stats[i].maxUs = 0;                                          // reset the running maximum
    }
}

/**
 * Starts a PROFILE_WINDOW_MS recording window if none is currently
 * active. No-op if already armed.
 *
 * @param reason Short label identifying why profiling was armed.
 * @returns void — starts the recording window as a side effect.
 */
void Arm(const char *reason) {                                       // starts a profiling window if none is currently active
    if (s_armed) return;                                              // already recording - don't restart the window
    s_armed   = true;                                                  // mark the window as active
    s_reason  = reason;                                                // remember why this window was armed
    s_startMs = millis();                                              // record the window's start time
    resetStats();                                                      // clear every phase's stats for the fresh window
    // Debug::log(), not APP::termMsgLog() - this must stay Serial/Telnet-only
    // (never sent to the app over UDP/MQTT telemetry), even with every
    // per-module debug flag off. termMsgLog() always forwards WRN-tier
    // lines to the app regardless of flag state (only DBG/SEC/GAP are
    // flag-gated), which is exactly what put these in the phone's TERM
    // console unexpectedly.
    Debug::log("[WRN] [APP::Profile] window armed, reason=[%s], recording for [%lu] ms", reason, (unsigned long)PROFILE_WINDOW_MS); // Serial/Telnet-only trace of the arm event
}

/**
 * Accumulates one phase-timing sample while a recording window is
 * active. No-op if not currently armed or the phase id is out of range.
 *
 * @param p        Phase this sample belongs to.
 * @param deltaUs  Sample duration, microseconds.
 * @returns void — accumulates the sample into that phase's stats as a side effect.
 */
void Record(Phase p, uint32_t deltaUs) {                             // accumulates one phase-timing sample, while armed
    if (!s_armed || p < 0 || p >= PH_COUNT) return;                    // not recording, or an invalid phase id
    PhaseStats &s = s_stats[p];                                        // this phase's running stats
    s.count++;                                                          // count this sample
    s.sumUs += deltaUs;                                                 // accumulate into the running sum
    if (deltaUs < s.minUs) s.minUs = deltaUs;                          // track the new minimum, if lower
    if (deltaUs > s.maxUs) s.maxUs = deltaUs;                          // track the new maximum, if higher
}

/**
 * Logs the per-phase min/avg/max timing summary for the completed
 * window, then disarms.
 *
 * @returns void — logs the summary and disarms as a side effect.
 */
static void report() {                                              // logs the completed window's per-phase timing summary
    uint32_t elapsedMs = millis() - s_startMs;                        // actual elapsed time for this window
    Debug::log("[WRN] [APP::Profile] ==== window [%s] done after [%lu] ms ====", s_reason, (unsigned long)elapsedMs); // window-complete banner line
    for (int i = 0; i < PH_COUNT; i++) {                               // walk every tracked phase
        const PhaseStats &s = s_stats[i];                              // this phase's final stats
        if (s.count == 0) continue;                                    // never sampled this window - nothing to report
        uint32_t avgUs = s.sumUs / s.count;                            // compute the average
        Debug::log("[WRN] [APP::Profile] %s: n=[%lu] min=[%lu]us avg=[%lu]us max=[%lu]us total=[%lu]us",
            PHASE_NAME[i], (unsigned long)s.count, (unsigned long)s.minUs, (unsigned long)avgUs, (unsigned long)s.maxUs, (unsigned long)s.sumUs); // per-phase summary line
    }
    s_armed = false;                                                   // disarm - ready for the next Arm() call
}

/**
 * Checks whether the active recording window has elapsed, triggering
 * report() if so. Call every loop() iteration.
 *
 * @returns void — may trigger report() as a side effect.
 */
void Tick() {                                                         // checks whether the active window has elapsed
    if (!s_armed) return;                                             // no window active
    if ((uint32_t)(millis() - s_startMs) >= PROFILE_WINDOW_MS) {       // window duration has elapsed
        report();                                                       // log the summary and disarm
    }
}

} // namespace PROFILE
