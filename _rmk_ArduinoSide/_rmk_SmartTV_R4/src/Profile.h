#pragma once                                                          // include this header only once per source file
/**
 * File: Profile.h
 * Description: Opt-in per-phase loop() execution-time recorder, for
 *              diagnosing whether a specific real-world situation
 *              (ambilight streaming, a motion trigger, a TV on/off
 *              transition, an incoming app command) correlates with any
 *              one phase of loop() slowing down. This is the runtime
 *              equivalent of the original firmware's compile-time-only
 *              ENABLE_EXECUTIONTIME macro (per-phase micros() timing for
 *              APP::Loop/DIF::Loop/MQTT::Loop/scheduler/UDPRAW/TV/MOTION/
 *              LED.show()) - same idea, armed on demand instead of always
 *              compiled in, and reported over the normal LOG channel
 *              instead of Serial-only.
 *
 *              Armed automatically by each of the four trigger call sites
 *              (see PROFILE::Arm()); once armed, PROFILE::Record() (called
 *              once per loop() phase, see the .ino) accumulates
 *              count/min/avg/max per Phase for up to PROFILE_WINDOW_MS
 *              (60s), then PROFILE::Tick() (called once per .ino loop()
 *              iteration) notices the window has elapsed, reports one
 *              WRN-tier line per phase, and disarms - no debug flag needed
 *              to see the result, same "cheap and always visible"
 *              precedent as UDPRAW::Loop()'s "ambilight fps" line. Only
 *              one recording runs at a time; a re-arm while already armed
 *              for a DIFFERENT reason is ignored (first trigger wins) so
 *              overlapping situations (e.g. an app command arriving
 *              mid-stream) don't reset an in-progress window.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <Arduino.h>                                                    // core Arduino types

namespace PROFILE {                                                     // loop-phase execution-time profiler subsystem namespace

enum Phase {                                                             // one entry per timed loop() phase
    PH_SERIAL_LIVENESS = 0,                                              // Serial liveness ping/pong phase
    PH_APP_LOOP,                                                         // APP::Loop() phase
    PH_DIF_LOOP,                                                         // DIF::Loop() phase
    PH_DIF_TICK_ASYNC,                                                   // DIF::TickAsyncSend() phase
    PH_MQTT_LOOP,                                                        // MQTT::Loop() phase
    PH_SCHED_RUN,                                                        // SCHED::RunTasks() phase
    PH_UDPRAW_LOOP,                                                      // UDPRAW::Loop() phase
    PH_TV_STATUS,                                                        // TV::Status() phase
    PH_TELNET_LOOP,                                                      // TELNET::Loop() phase
    PH_MOTION_STATUS,                                                    // MOTION::Status() phase
    PH_LED_REFRESH,                                                      // LED refresh/Show() phase
    PH_APP_COLORSYNC,                                                    // APP::TickColorSync() phase
    PH_COUNT                                                             // sentinel - total number of phases
};

extern const char* const REASON_UDPRAW;                                 // arm reason: ambilight streaming active
extern const char* const REASON_MOTION;                                 // arm reason: a motion trigger fired
extern const char* const REASON_TV_ON;                                  // arm reason: a TV on/off transition started
extern const char* const REASON_APP_MSG;                                // arm reason: an incoming app command arrived

/** Starts a 60s recording window if nothing is already armed. No-op while
    a window (for this or any other reason) is already in progress.
    @param reason One of the REASON_* strings identifying the trigger.
    @returns void — arms the profiling window as a side effect. */
void Arm(const char *reason);                                         // starts a measuring window

/** Adds one phase-timing sample. No-op while nothing is armed - the
    micros() calls bracketing each phase in the .ino still happen either
    way (cheap: 2 calls + a subtraction), but the sample itself is
    discarded when not recording.
    @param p Which loop() phase this sample belongs to.
    @param deltaUs Elapsed microseconds for this phase this iteration.
    @returns void — accumulates the sample into the active recording window as a side effect. */
void Record(Phase p, uint32_t deltaUs);                               // adds one measurement

/** Call exactly once per .ino loop() iteration, after every phase has
    reported via Record(). No-op while nothing is armed. Auto-reports (one
    line per phase) and disarms once PROFILE_WINDOW_MS has elapsed since
    Arm().
    @returns void — reports and disarms the window once its duration has elapsed, as a side effect. */
void Tick();                                                          // ends the window and prints the result

} // namespace PROFILE
