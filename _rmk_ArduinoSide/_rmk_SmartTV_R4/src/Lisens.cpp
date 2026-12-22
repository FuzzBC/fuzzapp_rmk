/**
 * File:        Lisens.cpp
 * Description: Ambient light sensor (lux) sampling and classification.
 *              Owns the periodic ADC sampling window (Setup()/Check()),
 *              the hysteresis-based bracket classification against
 *              LIGHT_SENS_LUX[], and the single choke point (setLux())
 *              that arms whichever active source (UDPRAW/TV/Motion)
 *              needs its own lux-driven brightness transition, plus a
 *              re-push of the lux-compensated diffuser brightness.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Lisens.h"                                                  // this file's own declarations
#include "Globals.h"                                                 // LISENS::State, shared board state
#include "Led.h"                                                     // LED::State, LED::T_LUX_BR_CHANGE
#include "Eeprom.h"                                                  // (transitively required by this module's dependents)
#include "Tv.h"                                                      // TV::State
#include "Motion.h"                                                  // MOTION::State, MOTION::T_MOTION_LUX_BR_CHANGE
#include "Udpraw.h"                                                  // UDPRAW::State, UDPRAW::T_UDPRAW_SET_COLOR
#include "DifLink.h"                                                 // DIF::PushLiveIfActive()
#include "AppLink.h"                                                 // APP::updLux()
#include "Debug.h"                                                   // DLOG_LISENS/DLOGV_LISENS macros

namespace LISENS {                                                   // ambient light sensor (lux) namespace

/**
 * Samples the initial lux level, classifies it against the threshold
 * table, and registers the periodic sampling task. Call once in setup().
 *
 * @returns void — seeds the initial lux level and schedules Check() as a side effect.
 */
void Setup() {                                                       // samples initial lux level, schedules periodic Check
    analogReadResolution(12);                                         // use full 12-bit ADC resolution for the light sensor

    uint16_t sensorValue = analogRead(LIGHT_SENSOR_PIN);              // one-shot initial reading
    LISENS::State.Average = sensorValue;                              // seed the running average with it

    int initialLux = 1;                                                // default to the darkest bracket
    const int numThresholds = 3;                                       // 3 thresholds define 4 brackets
    for (int i = 0; i < numThresholds; i++) {                          // walk the threshold table
        if (sensorValue < LIGHT_SENS_LUX[i]) { initialLux = i + 1; break; } // found the bracket this reading falls into
    }
    if (sensorValue >= LIGHT_SENS_LUX[numThresholds - 1]) initialLux = numThresholds + 1; // brighter than every threshold - brightest bracket
    LISENS::State.Lux = initialLux;                                    // seed the classified lux level

    LISENS::State.TaskID = SCHED::AddTask("LISENS_Setup", "LISENS_Check", Check, SCHED::Unit::MS,
                                            (LIGHT_SENSOR_CHECK_TIME / LIGHT_SENSOR_SAMPLES), 0, true); // register the periodic sampling task
}

/**
 * Accumulates ADC samples; when a full window completes, compares the
 * average against the LIGHT_SENS_LUX[] threshold table with hysteresis,
 * then arms whichever active source's lux-driven transition applies.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — accumulates a sample and may classify a new lux level as a side effect.
 */
void Check(SCHED::TaskId taskId) {                                  // accumulates ADC samples, applies hysteresis, updates lux
    (void)taskId;                                                      // unused parameter, silence the warning
    uint16_t sensorValue = analogRead(LIGHT_SENSOR_PIN);               // this sample's raw reading
    LISENS::State.SampleSum += sensorValue;                            // accumulate into the running sum
    LISENS::State.SampleCount++;                                       // count this sample

    if (LISENS::State.SampleCount >= LIGHT_SENSOR_SAMPLES) {           // the sampling window is complete
        LISENS::State.Average = LISENS::State.SampleSum / LISENS::State.SampleCount; // compute the window's average reading

        const int avg = LISENS::State.Average;                         // this window's average reading
        const int fix = LIGHT_SENSOR_LUX_FIX;                          // hysteresis margin
        const int numThresholds = 3;                                    // 3 thresholds define 4 brackets

        int nowLux = LISENS::State.Lux;                                // start from the current committed lux level
        int rawTarget = 1;                                              // default to the darkest bracket

        // -- PHASE 1: raw bracket --
        if (avg >= LIGHT_SENS_LUX[numThresholds - 1]) {                // brighter than every threshold
            rawTarget = numThresholds + 1;                              // brightest bracket
        } else {                                                        // somewhere within the threshold table
            for (int i = 0; i < numThresholds; i++) {                   // walk the threshold table
                if (avg < LIGHT_SENS_LUX[i]) { rawTarget = i + 1; break; } // found the raw bracket this average falls into
            }
        }

        // -- PHASE 2: hysteresis --
        if (rawTarget > LISENS::State.Lux) {                           // raw bracket suggests brightening
            int thresholdIdx = LISENS::State.Lux - 1;                   // threshold just above the current level
            if (avg >= (LIGHT_SENS_LUX[thresholdIdx] + fix)) nowLux = rawTarget; // only commit once past the threshold plus margin
        } else if (rawTarget < LISENS::State.Lux) {                    // raw bracket suggests dimming
            int dropIdx = rawTarget - 1;                                 // threshold just below the current level
            int multiplier = rawTarget;                                 // wider margin for a bigger drop
            int dropLimit = LIGHT_SENS_LUX[dropIdx] - (fix * multiplier); // the actual drop threshold, margin-scaled
            if (avg <= dropLimit) nowLux = rawTarget;                   // only commit once past the drop threshold
        }

        // -- PHASE 3: apply --
        // Held while the app forces a lux level (SET_TEST_LUX) - the sensor
        // must not override the test value until the test-mode timeout releases it.
        DLOGV_LISENS("avg=[%d] rawTarget=[%d] nowLux=[%d] (was [%d])", avg, rawTarget, nowLux, LISENS::State.Lux); // verbose log of the classification
        if (TestMode != _testmode_lux) setLux(nowLux);                 // apply the new lux level, unless a test override is active
        APP::updLux();                                                  // push the current lux reading to the app

        LISENS::State.SampleSum = 0;                                    // reset the sample accumulator for the next window
        LISENS::State.SampleCount = 0;                                  // reset the sample count for the next window
    }
}

/**
 * The single choke point for every lux change. Saves the new level (which
 * drives LED::getLuxAdaptFactor() for the TV/MOTION event animations),
 * arms UDPRAW/TV/MOTION's own lux-driven transition at the RAW EE speed
 * (T_UDPRAW_SET_COLOR / T_LUX_BR_CHANGE are deliberately not speed-
 * adapted), and re-pushes the lux-compensated diffuser brightness.
 *
 * @param newLux The newly-classified lux level.
 * @returns void — commits the new lux level and arms the appropriate transition as a side effect.
 */
void setLux(int newLux) {                                           // arms lux-driven transition for the active source
    if (LISENS::State.Lux == newLux) return;                          // no real change, nothing to do
    DLOG_LISENS("lux [%d] -> [%d]", LISENS::State.Lux, newLux);       // log the transition
    LISENS::State.Lux = newLux;                                        // commit the new level

    if (LED::State.Enabled) {                                          // the LED strip is currently enabled
        if (UDPRAW::State.Status) {                                    // Ambilight/UDPRAW owns the strip
            // Re-armed on every lux change, same as the colour/brightness
            // app-command paths - the non-TV zones should reflect lux
            // updates immediately, same as they already do for a manual
            // change while streaming. The per-packet TV zone path stays
            // untouched and unthrottled.
            SCHED::KillAllUnlocked();                                   // clear any in-flight non-TV ramp
            SCHED::AddTask("LISENS_Change_UDPRAW", "T_UDPRAW_SET_COLOR", UDPRAW::T_UDPRAW_SET_COLOR,
                          SCHED::Unit::MS, SMOOTH_CHANGE_TICK_MS, 0, false); // re-arm the non-TV fade toward the new brightness
        } else if (TV::State.Status) {                                 // the TV is on and owns the strip
            if (TV::State.Transitioning) {                              // the TV on/off sequence is still mid-flight
                // T_EFFECT_TV_ON/_OFF is still running (most commonly right
                // after the TV switches on, itself an ambient-light change
                // that can trigger this same lux re-arm mid-fade).
                // KillAllUnlocked() kills every unlocked task, and the TV
                // transition runs unlocked - without this guard the
                // transition would be killed mid-fade, leaving HB and the
                // TV strip stuck at a partial brightness. Lux is already
                // updated above, so the next re-arm once the transition
                // finishes picks up the current value correctly.
            } else {                                                    // TV is on and stable, not mid-transition
                SCHED::KillAllUnlocked();                                // clear any in-flight brightness ramp
                SCHED::AddTask("LISENS_Change_TV", "T_LUX_BR_CHANGE", LED::T_LUX_BR_CHANGE,
                              SCHED::Unit::MS, SMOOTH_CHANGE_TICK_MS, 0, false); // arm the TV-zone lux brightness ramp
            }
        } else if (MOTION::State.Status == motCOM || MOTION::State.Status == motBED || MOTION::State.Status == motAUTOOFF) { // motion is lit-and-holding
            // Lit-and-holding only. Only fires while MOTION::State.Transitioning
            // is false (no on/off animation currently claiming these pixels),
            // and re-checks that flag every tick of its own rather than
            // tracking a task id across motion's kill sites (that tracked-id
            // approach caused two real production bugs - see 02_REGRESSION.md).
            if (MOTION::State.Transitioning) {                          // a real motion on/off transition owns these pixels
                // skip - a real transition owns these pixels right now
            } else if (SCHED::IsTaskNameActive("T_MOTION_LUX_BR_CHANGE")) { // the motion lux ramp is already running
                // Already running - it re-reads LISENS::State.Lux fresh every
                // tick, so it picks up this new value on its own next step.
                // Deliberately not killed here: killing unconditionally on
                // every lux change used to also kill an unrelated, not-yet-
                // fired T_EFFECT_MOTION_OFF sitting in the same table
                // (confirmed live: motion stuck lit).
            } else {                                                    // no ramp running yet - start one
                SCHED::AddTask("LISENS_Change_MOTION", "T_MOTION_LUX_BR_CHANGE", MOTION::T_MOTION_LUX_BR_CHANGE,
                              SCHED::Unit::MS, SMOOTH_CHANGE_TICK_MS, 0, false); // arm the motion-zone lux brightness ramp
            }
        }
    }

    // Lux already updated above, so DIF::TurnOn()'s own LED::getLuxBrightness()
    // call picks up the new level immediately instead of waiting for the next
    // auto-on trigger.
    DIF::PushLiveIfActive();                                           // re-push the diffuser's brightness at the new lux level
}

/**
 * Resets the sample accumulator and reschedules the sampling task from
 * now - call after any LED brightness transition to stop a stale reading
 * from triggering an unwanted lux change.
 *
 * @returns void — resets the sample accumulator and reschedules sampling as a side effect.
 */
void ResetTime() {                                                   // resets sample accumulator, reschedules sampling task
    LISENS::State.SampleSum = 0;                                       // clear the accumulated sample sum
    LISENS::State.SampleCount = 0;                                     // clear the accumulated sample count
    SCHED::ResetTime(LISENS::State.TaskID);                            // restart the sampling task's interval countdown from now
}

/**
 * DIAG_HEALTH CAT_LISENS - logs this module's full state: config, live
 * sampling state, lux adaptation factor, and the threshold/offset tables.
 *
 * @returns void — logs the LISENS diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "==== LUX  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "Pin [%d] check every [%d] ms samples [%d] lux fix [%d]", // report pin, check every, samples, lux fix
        LIGHT_SENSOR_PIN, LIGHT_SENSOR_CHECK_TIME, LIGHT_SENSOR_SAMPLES, LIGHT_SENSOR_LUX_FIX);

    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "==== LUX  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "Level [%d] average [%d] raw ADC [%d]", // report level, average, raw ADC
        LISENS::State.Lux, LISENS::State.Average, analogRead(LIGHT_SENSOR_PIN));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "Samples taken [%lu] sample sum [%lu] task id [%d]", // report samples taken, sample sum, task id
        LISENS::State.SampleCount, LISENS::State.SampleSum, (int)LISENS::State.TaskID);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "Adapt factor [%d] %%", LED::getLuxAdaptFactor()); // report adapt factor

    APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "==== LUX  thresholds ===="); // section header
    for (int i = 0; i < 3; i++) {                                     // the three thresholds between the four levels
        APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "  Level [%d] below [%d]", i + 1, LIGHT_SENS_LUX[i]); // report level, below
    }
    for (int i = 0; i < 4; i++) {                                     // the brightness added at each level
        APP::termMsgLog(APP_LOG_INF, APP_SRC_LUX, "LISENS", __func__, "  Level [%d] offset [+%d]", i + 1, LUX_BRIGHTNESS_OFFSET[i]); // report level, offset
    }
}

} // namespace LISENS
