/**
 * File:        Tv.cpp
 * Description: TV on/off detection and the full boot/shutdown lighting
 *              sequence engine. Owns the debounced TV-pin read
 *              (Status()), the TV-on master dispatcher (T_EFFECT_TV_ON)
 *              and its 12 sub-effects plus 4 parallel HB helper
 *              animations, the TV-off master dispatcher
 *              (T_EFFECT_TV_OFF) and its 8 sub-effects, the on/off
 *              trigger log, and the top-level On()/Off() handlers that
 *              prepare state and launch the chosen sequence.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Tv.h"                                                      // this file's own declarations
#include "Globals.h"                                                 // TV::State, shared board state, TimeNow
#include "Led.h"                                                     // LED:: pixel/zone helpers, TG_* transition helpers
#include "Lisens.h"                                                  // LISENS::ResetTime()
#include "Eeprom.h"                                                  // EE::Get()
#include "Hb.h"                                                      // HB::State, HB::StartEffect(), HB::EndTask()
#include "AppLink.h"                                                 // APP::updDeltaColors/updStatus/termMsgLog, APP::Am
#include "DifLink.h"                                                 // DIF::AutoOn/AutoOff
#include "Motion.h"                                                  // MOTION::State
#include "Udpraw.h"                                                  // UDPRAW::State.Status (ambilight guard)
#include <string.h>                                                  // memcpy
#include <TimeLib.h>                                                 // hour()/minute()/second()/day()/month()/year() (Debug()'s event log)

namespace TV {                                                       // TV on/off detection + boot/shutdown effect engine namespace

/**
 * Reads TV_PIN each loop and fires On()/Off() on a stable, debounced
 * transition. TestMode _testmode_tvOn/_testmode_tvOff override the pin
 * reading. Skips dispatch while UDPRAW owns the strip.
 *
 * @returns void — reads the TV pin and may trigger On()/Off() as a side effect.
 */
void Status() {                                                      // reads/debounces the TV pin, fires On()/Off() on stable change
    TV::State.PrevPinValue = TV::State.PinValue;                      // remember the previous scaled reading

    TV::State.PinValue = analogRead(TV_PIN) / TV_ADC_DIVIDER;         // read + scale the TV sense pin
    DLOGV_TV("raw pin [%d] -> scaled [%d]", TV::State.PinValue * TV_ADC_DIVIDER, TV::State.PinValue); // verbose log of the reading

    if (TestMode == _testmode_tvOn) {                                 // test mode forces TV ON
        TV::State.PinValue = TV_TEST_PIN_ON;                          // override with the "on" test value
    } else if (TestMode == _testmode_tvOff) {                        // test mode forces TV OFF
        TV::State.PinValue = TV_TEST_PIN_OFF;                         // override with the "off" test value
    }

    TV::State.ReadPin = true;                                         // default to "on" reading
    if (TV::State.PinValue >= 15) {                                   // pin value indicates "off"
        TV::State.ReadPin = false;                                    // flip to "off" reading
    }

    if (TV::State.ReadPin != TV::State.LastStatus) {                 // raw reading changed since last tick
        TV::State.LastDebounceTime = TimeNow;                         // restart the debounce timer
    }

    if (TimeNow - TV::State.LastDebounceTime > TV_DEBOUNCE_TIME) {    // reading has been stable long enough (rollover-safe)
        if (TimeNow - TV::State.LastReadStatus > TV_READ_STATUS_TIME) { // evaluate once per interval (rollover-safe)
            if (TV::State.Transitioning && !SCHED::IsTaskNameActive("T_EFFECT_TV_ON") && !SCHED::IsTaskNameActive("T_EFFECT_TV_OFF")) { // the sequence was killed by another animation
                TV::State.Transitioning = false;                      // a stale flag would block lux updates and MQTT reconnects for good
            }
            if (TV::State.ReadPin != TV::State.Status) {              // debounced value differs from the committed state
                DLOG_TV("debounced status change [%s] -> [%s]",
                    TV::State.Status ? "ON" : "OFF", TV::State.ReadPin ? "ON" : "OFF"); // log the transition
                TV::State.Status = TV::State.ReadPin;                 // commit the new state

                if (!UDPRAW::State.Status) {                          // Ambilight/UDPRAW doesn't own the strip
                    if (TV::State.Status) {                            // transitioned to ON
                        On();                                          // fire the on-sequence
                    } else {                                            // transitioned to OFF
                        Off();                                          // fire the off-sequence
                    }
                }
            }

            TV::State.LastReadStatus = TimeNow;                       // record this evaluation's timestamp
        }
    }

    TV::State.LastStatus = TV::State.ReadPin;                        // remember this tick's raw reading for the next debounce check
}

/* * * * * * * * * * * * * * * * * * * * * * * * */
/* TV ON / OFF EFFECT TASKS  * * * * * * * * * * */
/* * * * * * * * * * * * * * * * * * * * * * * * */

/**
 * TV-on master task: fades to black, then dispatches the configured TV
 * sub-effect and HB helper back-to-back each tick until both report
 * SCHED::TASK_DONE, then hands off to HB::StartEffect().
 *
 * @param taskId This task's own scheduler id.
 * @returns void — advances the TV-on sequence as a side effect.
 */
void T_EFFECT_TV_ON(SCHED::TaskId taskId) {                         // TV-on master task, dispatches sub-effect + HB helper
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state

    if (S.phase == 0) {                                              // initial fade-to-black phase
        const int increment = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
        bool anyChanged = LED::FadeAllToZero(increment);              // step every LED toward black

        if (anyChanged) {                                             // still fading
            LED::Show();                                               // push this frame to the strip
        } else {                                                       // fully black - move on to the real effect
            S.phase = 1; S.paramA = 0; S.paramB = 0;                   // reset scratch state for phase 1
            HB::State.Phase = 1; HB::State.ParamA = 0;                 // reset HB's own scratch state too

            SCHED::SetInterval(taskId, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // arm the per-tick delay
            APP::updDeltaColors();                                     // push the now-black state to the app
        }
        return;                                                        // done for this tick
    }

    if (S.phase != SCHED::TASK_DONE) {                                // the TV sub-effect hasn't finished yet
        int tvEffIdx = EE::Get(EE_TV_ON_EFF);                         // configured TV-on sub-effect index
        if (tvEffIdx < 0 || tvEffIdx >= TV_ON_HANDLERS_COUNT) tvEffIdx = 0; // clamp to a valid handler index

        if (tvEffIdx == 6) S.paramB = 0;                                // effect 6 wants paramB=0 (MidToExt anchor set A)
        else if (tvEffIdx == 7) S.paramB = 1;                          // effect 7 wants paramB=1 (MidToExt anchor set B)
        else if (tvEffIdx == 8) S.paramB = 220;                        // effect 8 (ComEffect) uses paramB as a brightness seed

        // Per-tick trace, off by default (Verbose only) - the 18 individual
        // TV_ON/TV_OFF sub-effect handlers have no logging of their own
        // (would mean instrumenting each one nearly identically), so this
        // dispatcher-level line is what actually shows an effect stepping
        // tick by tick - phase/paramA/paramB is enough to see it progress,
        // and LED::setPixel()'s own DLOGV_LED shows what each tick wrote.
        DLOGV_TV("tick tvEff=[%d] phase=[%d] paramA=[%d] paramB=[%d]", tvEffIdx, S.phase, S.paramA, S.paramB); // verbose per-tick trace

        TV_ON_HANDLERS[tvEffIdx](taskId);                              // dispatch to the configured TV-on sub-effect
    }

    if (HB::State.Phase != SCHED::TASK_DONE) {                        // the HB helper hasn't finished yet
        int hbEffIdx = EE::Get(EE_TV_ON_HB_EFF);                       // configured HB helper index
        if (hbEffIdx < 0 || hbEffIdx >= HB_ON_HANDLERS_COUNT) hbEffIdx = 0; // clamp to a valid handler index
        HB_ON_HANDLERS[hbEffIdx](taskId);                              // dispatch to the configured HB helper
    }

    LED::Show();                                                       // push this frame to the strip
    LISENS::ResetTime();                                               // reset the license-check idle timer (real user activity)

    if (S.phase == SCHED::TASK_DONE && HB::State.Phase == SCHED::TASK_DONE) { // both the TV and HB sides are fully done
        DLOG_TV("T_EFFECT_TV_ON done (tv effect [%d], hb effect [%d])", EE::Get(EE_TV_ON_EFF), EE::Get(EE_TV_ON_HB_EFF)); // log completion
        APP::updDeltaColors();                                         // push the final colors to the app
        SCHED::KillAllUnlocked();                                      // clear any stray unlocked tasks
        TV::State.Transitioning = false;                               // the on-sequence is no longer in flight

        HB::StartEffect(false, true, false);                           // hand off to HB's normal idle-effect loop
    }
}

/**
 * TV-on default: fades all main-zone LEDs to their lux-adjusted EEPROM
 * brightness. HB driven inline by T_EFFECT_H_FadeOn.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_Default(SCHED::TaskId tID) {                    // TV-on default: fades all zones to lux-adjusted EEPROM brightness
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    bool LedChanged = false;                                          // true if any LED is still moving toward its target
    const uint8_t inc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

    for (int i = 0; i < LED_NUM - LED_HB_NUM_FAKE; i++) {              // walk every real (non-HB) LED
        uint8_t targetLux = LED::getLuxBrightness(LED::State.StoredBrightness[i]); // this LED's lux-adjusted target brightness
        if (LED::TG_BRIGHTNESS_ToStoredColor(i, targetLux, inc, false)) { // step toward it, using its stored color
            LedChanged = true;                                          // still moving
        }
    }

    if (!LedChanged) {                                                 // every LED has reached its target
        APP::updDeltaColors();                                          // push the final colors to the app
        S.phase = SCHED::TASK_DONE;                                     // mark this sub-effect as complete
    } else {                                                            // still fading
        LED::Show();                                                    // push this frame to the strip
    }
}

/**
 * TV-on effect 1: random-order brightness ramp (via LED::State.PixelOrder[])
 * then a colour-sync pass. HB driven inline by T_EFFECT_H_FadeOn.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_1_RandomStatic(SCHED::TaskId tID) {             // TV-on effect 1: random-order brightness ramp then colour sync
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int maxLeds = LED_NUM - LED_HB_NUM_FAKE;                     // total real (non-HB) LED count

    if (S.phase == 1) {                                                // brightness-ramp phase
        if (S.paramA < maxLeds) {                                      // more LEDs left to bring up
            const int inc      = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
            const int l        = LED::State.PixelOrder[S.paramA];       // next LED index, in shuffled order
            const int targetBr = LED::getLuxBrightness(LED::State.StoredBrightness[l]); // this LED's lux-adjusted target brightness
            bool stillFading = false;                                   // whether this LED is still stepping

            if (LED::TG_BRIGHTNESS_ToTargetColor(l, targetBr, inc, false)) { // step toward the target, using its target color
                stillFading = true;                                      // still moving
            }

            if (!stillFading) {                                         // this LED has reached its target
                APP::updDeltaColors();                                   // push the updated colors to the app
                S.paramA++;                                              // move on to the next LED in the shuffled order
            }
            LED::Show();                                                // push this frame to the strip
        } else {                                                        // every LED has been ramped
            S.phase = 2; S.paramA = 0; S.paramB = 0;                     // move on to the colour-sync phase
        }
        return;                                                         // done for this tick
    }

    if (S.phase == 2) {                                                 // colour-sync phase
        bool changed = false;                                           // whether any LED is still transitioning color
        const int inc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

        for (int i = 0; i < maxLeds; i++) {                             // walk every real LED
            if (LED::TG_TEMPCOLOR(i, LED::State.StoredColor[i].r, LED::State.StoredColor[i].g, LED::State.StoredColor[i].b, inc)) { // step its color toward the stored value
                LED::setPixel(i, LED::State.TargetColor[i].r, LED::State.TargetColor[i].g, LED::State.TargetColor[i].b, LED::State.CurrentBrightness[i], false); // paint with the interpolated color
                changed = true;                                          // still transitioning
            }
        }

        if (changed) {                                                  // still transitioning
            LED::Show();                                                // push this frame to the strip
        } else {                                                        // every LED's color has converged
            APP::updDeltaColors();                                      // push the final colors to the app
            S.phase = SCHED::TASK_DONE;                                 // mark this sub-effect as complete
        }
        return;                                                         // done for this tick
    }
}

/**
 * TV-on effect 2: mid-to-out zone-by-zone bloom (+50%), then colour adopt,
 * then normalise to 100%. HB runs in parallel via T_EFFECT_H_CenterBloom.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_2_MidToOutSep(SCHED::TaskId tID) {              // TV-on effect 2: mid-to-out zone-by-zone bloom then normalise
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase = S.phase;                                        // current sub-phase
    const int ta    = S.paramA;                                       // current zone-relative progress index
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

    if (phase >= 1 && phase <= 10) {                                   // bloom phases: 1-5 bloom, 6-10 colour-adopt, one zone each
        int halfLeds, sMin, sMax;                                      // this zone's half-count and outer bounds
        int activeStep = (phase > 5) ? (phase - 5) : phase;             // map phase 6-10 back onto zone 1-5
        bool tvDone = false;                                            // true if activeStep matched no real zone

        switch (activeStep) {                                           // resolve this zone's bounds
            case 1: halfLeds = LED_TV_NUM   >> 1; sMin = halfLeds;      sMax = halfLeds - 1;              break; // TV ring zone
            case 2: halfLeds = LED_COM_NUM  >> 1; sMin = LED::COM(0);    sMax = LED::COM(LED_COM_NUM - 1);   break; // COM zone
            case 3: halfLeds = LED_UCOM_NUM >> 1; sMin = LED::UCOM(0);   sMax = LED::UCOM(LED_UCOM_NUM - 1); break; // UCOM zone
            case 4: halfLeds = LED_BED_NUM  >> 1; sMin = LED::BED(0);    sMax = LED::BED(LED_BED_NUM - 1);   break; // BED zone
            case 5: halfLeds = LED_LAMP_NUM >> 1; sMin = LED::LAMP(0);   sMax = LED::LAMP(LED_LAMP_NUM - 1); break; // LAMP zone
            default: tvDone = true; break;                              // shouldn't happen, guards against an out-of-range phase
        }

        if (!tvDone) {                                                  // a real zone matched
            if (ta < halfLeds) {                                        // this zone's bloom/adopt still in progress
                bool moved = false;                                     // whether either symmetric pixel is still moving
                int led[2] = { sMax - ta, sMin + ta };                  // this tick's symmetric pixel pair

                for (int i = 0; i < 2; i++) {                            // walk both pixels of the pair
                    int p = led[i];                                     // this pixel's real index
                    bool changed = false;                                // whether this pixel moved

                    if (phase <= 5) {                                    // bloom sub-phase (phases 1-5)
                        int bloomBr = (LED::getLuxBrightness(LED::State.StoredBrightness[p]) * 15) / 10; // +50% bloom target
                        changed = LED::TG_BRIGHTNESS(p, bloomBr, brInc); // step brightness toward the bloom target
                        if (changed) LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, LED::State.CurrentBrightness[p], false); // paint at the stepped brightness
                    } else {                                             // colour-adopt sub-phase (phases 6-10)
                        changed = LED::TG_COLOR(p, LED::State.StoredColor[p].r, LED::State.StoredColor[p].g, LED::State.StoredColor[p].b, brInc); // step color toward the stored value
                        if (changed) LED::setPixel(p, LED::State.CurrentColor[p].r, LED::State.CurrentColor[p].g, LED::State.CurrentColor[p].b, LED::State.CurrentBrightness[p], false); // paint the interpolated color
                    }
                    if (changed) moved = true;                          // track whether anything moved this tick
                }

                if (moved) { LED::Show(); }                             // still animating - push this frame
                else { APP::updDeltaColors(); S.paramA++; S.paramB = 0; } // pair settled - advance to the next pixel pair
            } else {                                                     // this zone's pass is complete
                S.phase++; S.paramA = 0; S.paramB = 0;                  // move on to the next phase (next zone or next stage)
            }
        }
        return;                                                         // done for this tick
    }

    if (phase == 11) {                                                  // final normalise-to-100% phase
        bool tvLedsDone = true;                                         // true once every LED has settled at its true target
        const int limit = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count

        for (int i = 0; i < limit; i++) {                                // walk every real LED
            if (LED::TG_BRIGHTNESS_ToCurrentColor(i, LED::getLuxBrightness(LED::State.StoredBrightness[i]), brInc)) { // step brightness down from the +50% bloom to 100%
                tvLedsDone = false;                                      // still settling
            }
        }
        LED::Show();                                                    // push this frame to the strip
        if (tvLedsDone) {                                                // every LED has settled
            APP::updDeltaColors();                                      // push the final colors to the app
            S.phase = SCHED::TASK_DONE;                                 // mark this sub-effect as complete
        }
    }
}

/**
 * TV-on effect 3: all zones bloom (+50%) simultaneously from center, then
 * colour adopt, then normalise. HB runs in parallel via T_EFFECT_H_CenterBloom.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_3_MidToOutAll(SCHED::TaskId tID) {              // TV-on effect 3: all zones bloom simultaneously from center
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase = S.phase;                                        // current sub-phase
    const int ta    = S.paramA;                                       // current zone-relative progress index
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

    if (phase == 1) {                                                  // simultaneous bloom phase
        struct Zone { int sMin, sMax, half; };                         // one zone's bounds + half-count
        const Zone zones[] = {                                          // every zone's bloom bounds, all animated together
            { LED::TV(LED_TV_NUM >> 1),    LED::TV((LED_TV_NUM >> 1) - 1),   LED_TV_NUM >> 1   }, // TV ring zone
            { LED::COM(LED_COM_NUM >> 1),  LED::COM((LED_COM_NUM >> 1) - 1), LED_COM_NUM >> 1  }, // COM zone
            { LED::UCOM(0),                LED::UCOM(LED_UCOM_NUM - 1),       1                 }, // UCOM zone
            { LED::BED(LED_BED_NUM >> 1),  LED::BED((LED_BED_NUM >> 1) - 1), LED_BED_NUM >> 1  }, // BED zone
            { LED::LAMP(0),                LED::LAMP(LED_LAMP_NUM - 1),       LED_LAMP_NUM >> 1 }  // LAMP zone
        };

        bool tvActive = false;                                          // true while any zone still has pixels blooming
        int maxHalf = 0;                                                 // widest zone's half-count, for the phase-transition check

        for (int i = 0; i < 5; i++) {                                    // walk every zone
            if (zones[i].half > maxHalf) maxHalf = zones[i].half;        // track the widest zone
            if (ta < zones[i].half) {                                    // this zone still has pixels left to bloom
                int led[2] = { zones[i].sMax - ta, zones[i].sMin + ta }; // this tick's symmetric pixel pair for this zone
                for (int j = 0; j < 2; j++) {                             // walk both pixels of the pair
                    int p = led[j];                                      // this pixel's real index
                    int tvBloom = (LED::getLuxBrightness(LED::State.StoredBrightness[p]) * 15) / 10; // +50% bloom target
                    if (LED::TG_BRIGHTNESS_ToTargetColor(p, tvBloom, brInc)) { // step brightness toward the bloom target
                        tvActive = true;                                  // still blooming
                    }
                }
            }
        }

        if (!tvActive) {                                                 // no zone's pixels moved this tick
            APP::updDeltaColors();                                      // push the updated colors to the app
            if (ta >= maxHalf) { S.phase = 2; S.paramA = 0; }            // every zone fully bloomed - move to colour-adopt
            else                { S.paramA++;                }          // otherwise advance to the next pixel pair
        }
        if (tvActive) LED::Show();                                      // push this frame if anything actually moved
        return;                                                          // done for this tick
    }

    if (phase == 2 || phase == 3) {                                     // colour-adopt (2) then normalise (3)
        bool mainMoving = false;                                        // true while any LED is still transitioning
        const int limit = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count

        for (int i = 0; i < limit; i++) {                                // walk every real LED
            bool changed = (phase == 2)
                ? LED::TG_COLOR(i, LED::State.StoredColor[i].r, LED::State.StoredColor[i].g, LED::State.StoredColor[i].b, brInc) // phase 2: step color toward stored value
                : LED::TG_BRIGHTNESS(i, LED::getLuxBrightness(LED::State.StoredBrightness[i]), brInc); // phase 3: step brightness down to 100%
            if (changed) {                                               // this LED moved
                LED::setPixel(i, LED::State.CurrentColor[i].r, LED::State.CurrentColor[i].g, LED::State.CurrentColor[i].b, LED::State.CurrentBrightness[i], false); // paint at its current interpolated state
                mainMoving = true;                                       // still transitioning
            }
        }
        if (!mainMoving) {                                               // every LED has settled for this phase
            S.phase = (phase == 2) ? 3 : SCHED::TASK_DONE;               // move on to normalise, or finish entirely
            S.paramA = 0;                                                // reset progress for the next phase
            APP::updDeltaColors();                                       // push the updated colors to the app
        }
        if (mainMoving) LED::Show();                                     // push this frame if anything actually moved
    }
}

/**
 * TV-on effects 4 & 5: two points travel 180deg apart around the TV ring
 * (+50% bloom), then normalise. Effect 4 starts at offset 0, effect 5 at a
 * random offset. HB runs in parallel via T_EFFECT_H_CenterBloom.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_4_5_HalfRun(SCHED::TaskId tID) {                // TV-on effects 4/5: two points travel 180deg apart on TV ring
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase   = S.phase;                                       // current sub-phase
    const int ta      = S.paramA;                                       // current travel progress
    const int offset  = S.paramB;                                       // this run's starting offset around the ring
    const int brInc   = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int tvCount = LED_TV_NUM;                                     // total TV-ring LED count
    const int halfTv  = tvCount >> 1;                                   // half the ring, the travel distance to the opposite point

    if (phase == 1) {                                                   // offset-selection phase (fires once)
        S.paramB = (EE::Get(EE_TV_ON_EFF) == 4) ? 0 : random(0, halfTv); // effect 4: fixed offset 0; effect 5: random offset
        S.phase = 2;                                                     // move on to the travel phase
        return;                                                          // done for this tick
    }

    if (phase == 2) {                                                   // travel phase - two points circle the ring together
        if (ta < halfTv) {                                               // still traveling
            bool tvActive = false;                                       // true while either point is still moving
            int indices[2] = {                                           // this tick's two symmetric ring positions
                (offset + ta) % tvCount,                              // pixel of the first runner
                (offset + halfTv + ta) % tvCount                      // pixel of the second runner, half a ring away
            };
            for (int i = 0; i < 2; i++) {                                 // walk both points
                int p = indices[i];                                      // this point's real index
                int tvBloom = (LED::getLuxBrightness(LED::State.StoredBrightness[p]) * 15) / 10; // +50% bloom target
                if (LED::TG_BRIGHTNESS_ToStoredColor(p, tvBloom, brInc)) { // step brightness toward the bloom target, using stored color
                    tvActive = true;                                     // still blooming
                }
            }
            if (!tvActive) { APP::updDeltaColors(); S.paramA++; }       // both points settled - advance the travel position
            LED::Show();                                                // push this frame to the strip
        } else {                                                         // both points have traveled the full half-ring
            S.phase = 3; S.paramA = 0; S.paramB = 0;                    // move on to the normalise phase
        }
        return;                                                          // done for this tick
    }

    if (phase == 3) {                                                   // normalise-to-100% phase
        bool mainMoving = false;                                        // true while any LED is still settling
        const int limit = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count

        for (int i = 0; i < limit; i++) {                                // walk every real LED
            if (LED::TG_BRIGHTNESS_ToStoredColor(i, LED::getLuxBrightness(LED::State.StoredBrightness[i]), brInc)) { // step brightness down to 100%
                mainMoving = true;                                       // still settling
            }
        }
        LED::Show();                                                    // push this frame to the strip
        if (!mainMoving) {                                               // every LED has settled
            APP::updDeltaColors();                                       // push the final colors to the app
            S.phase = SCHED::TASK_DONE;                                  // mark this sub-effect as complete
        }
    }
}

/**
 * TV-on effects 6 & 7: multi-anchor expansion from fixed TV midpoints
 * (+50% bloom), then fill, then normalise. HB runs in parallel via
 * T_EFFECT_H_CenterBloom.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_6_7_MidToExt(SCHED::TaskId tID) {               // TV-on effects 6/7: multi-anchor expansion from fixed TV midpoints
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase = S.phase;                                        // current sub-phase
    const int ta    = S.paramA;                                       // current expansion progress
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

    if (phase == 1) {                                                  // anchor-expansion phase
        int anchors[4];                                                 // this effect's 4 fixed anchor points
        int maxIter;                                                    // how many steps the expansion runs

        if (EE::Get(EE_TV_ON_EFF) == 6) {                                // effect 6's anchor set
            anchors[0] = LED::TV(14); anchors[1] = LED::TV(15);       // inner pair, bottom centre
            anchors[2] = LED::TV(0);  anchors[3] = LED::TV(29);       // outer pair, ring ends
            maxIter = 5;                                                  // effect 6 expands over 5 steps
        } else {                                                          // effect 7's anchor set
            anchors[0] = LED::TV(7);  anchors[1] = LED::TV(22);       // middle of the left and right side, moving one way
            anchors[2] = LED::TV(7);  anchors[3] = LED::TV(22);       // same two pixels, moving the other way
            maxIter = 4;                                                  // effect 7 expands over 4 steps
        }

        if (ta < maxIter) {                                              // still expanding
            bool tvActive = false;                                       // true while any anchor's edge is still moving
            int targets[4] = { anchors[0] - ta, anchors[1] + ta, anchors[2] + ta, anchors[3] - ta }; // this tick's 4 expanding positions

            for (int i = 0; i < 4; i++) {                                 // walk all 4 expanding positions
                int p = targets[i];                                      // this position's real index
                if (p < LED::TV(0) || p > LED::TV(LED_TV_NUM - 1)) continue; // skip if it's fallen off the TV ring
                int tvBloom = (LED::getLuxBrightness(LED::State.StoredBrightness[p]) * 15) / 10; // +50% bloom target
                if (LED::TG_BRIGHTNESS_ToStoredColor(p, tvBloom, brInc)) { // step brightness toward the bloom target
                    tvActive = true;                                     // still blooming
                }
            }
            if (!tvActive) { APP::updDeltaColors(); S.paramA++; }       // all 4 settled - advance the expansion
            LED::Show();                                                // push this frame to the strip
        } else {                                                         // expansion complete
            S.phase = 2; S.paramA = 0;                                   // move on to the fill phase
        }
        return;                                                          // done for this tick
    }

    if (phase == 2 || phase == 3) {                                     // fill-remaining-TV (2) then normalise-everything (3)
        bool mainMoving = false;                                        // true while any LED is still settling
        const int limit = (phase == 2) ? LED_TV_NUM : (LED_NUM - LED_HB_NUM_FAKE); // scope: TV ring only, or every real LED

        for (int i = 0; i < limit; i++) {                                // walk the appropriate LED range for this phase
            int p = (phase == 2) ? LED::TV(i) : i;                       // resolve the real index for this phase's scope
            if (LED::TG_BRIGHTNESS_ToStoredColor(p, LED::getLuxBrightness(LED::State.StoredBrightness[p]), brInc)) { // step brightness toward its true target
                mainMoving = true;                                       // still settling
            }
        }
        if (!mainMoving) {                                               // every LED in scope has settled
            APP::updDeltaColors();                                       // push the updated colors to the app
            S.phase = (phase == 2) ? 3 : SCHED::TASK_DONE;               // move on to normalise-everything, or finish entirely
        }
        if (mainMoving) LED::Show();                                     // push this frame if anything actually moved
    }
}

/**
 * TV-on effect 8: COM scanner - center pop, outward scan, fill back, then
 * global normalise. HB runs in parallel via T_EFFECT_H_LinearSweep.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_8_ComEffect(SCHED::TaskId tID) {                // TV-on effect 8: COM scanner center pop and outward scan
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase     = S.phase;                                    // current sub-phase
    const int ta        = S.paramA;                                   // current scan progress
    const int brInc     = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int targetBr  = LED::getLuxBrightness(S.paramB);            // brightness seed (set by T_EFFECT_TV_ON's dispatcher)
    const int halfCom    = LED_COM_NUM >> 1;                            // half the COM zone
    const int lL         = halfCom - 1;                                 // left-center COM index
    const int lR         = halfCom;                                     // right-center COM index

    if (phase == 1) {                                                  // center-pop phase
        bool centerBusy = false;                                        // true while the two center pixels are still ramping
        int centers[2] = { LED::COM(lL), LED::COM(lR) };                // the two center COM pixels

        for (int i = 0; i < 2; i++) {                                    // walk both center pixels
            int p = centers[i];                                         // this pixel's real index
            if (LED::TG_BRIGHTNESS_ToStoredColor(p, targetBr, 20)) {    // step brightness toward the seed target
                centerBusy = true;                                       // still ramping
            }
        }
        if (!centerBusy) { APP::updDeltaColors(); S.phase = 2; S.paramA = 0; } // both settled - move to the outward scan
        LED::Show();                                                    // push this frame to the strip
        return;                                                          // done for this tick
    }

    if (phase == 2) {                                                  // outward-scan phase (leaves a fading trail behind)
        if (ta < halfCom) {                                              // scan still in progress
            int activeL = LED::COM(lL - ta), activeR = LED::COM(lR + ta); // this tick's scan-front pixels
            LED::setPixel(activeL, LED::State.StoredColor[activeL].r, LED::State.StoredColor[activeL].g, LED::State.StoredColor[activeL].b, targetBr, false); // light the left scan front
            LED::setPixel(activeR, LED::State.StoredColor[activeR].r, LED::State.StoredColor[activeR].g, LED::State.StoredColor[activeR].b, targetBr, false); // light the right scan front
            if (ta > 0) {                                                 // there was a previous scan front
                int prevL = LED::COM(lL - (ta - 1)), prevR = LED::COM(lR + (ta - 1)); // the previous tick's scan-front pixels
                LED::setPixel(prevL, LED::State.StoredColor[prevL].r, LED::State.StoredColor[prevL].g, LED::State.StoredColor[prevL].b, 10, false); // dim the trailing left pixel
                LED::setPixel(prevR, LED::State.StoredColor[prevR].r, LED::State.StoredColor[prevR].g, LED::State.StoredColor[prevR].b, 10, false); // dim the trailing right pixel
            }
            APP::updDeltaColors(); S.paramA++;                          // advance the scan front
            LED::Show();                                                // push this frame to the strip
        } else {                                                         // scan reached the ends of the COM zone
            S.phase = 3; S.paramA = 0;                                   // move on to the fill-back phase
        }
        return;                                                          // done for this tick
    }

    if (phase == 3) {                                                  // fill-back phase (fills the COM zone from the outside in)
        if (ta < halfCom) {                                              // fill still in progress
            int pL = LED::COM(ta), pR = LED::COM(LED_COM_NUM - 1 - ta); // this tick's fill-front pixels
            bool movingL = LED::TG_BRIGHTNESS(pL, targetBr, 15);        // step the left fill front toward target
            bool movingR = LED::TG_BRIGHTNESS(pR, targetBr, 15);        // step the right fill front toward target
            if (movingL) LED::setPixel(pL, LED::State.StoredColor[pL].r, LED::State.StoredColor[pL].g, LED::State.StoredColor[pL].b, LED::State.CurrentBrightness[pL], false); // paint the left front
            if (movingR) LED::setPixel(pR, LED::State.StoredColor[pR].r, LED::State.StoredColor[pR].g, LED::State.StoredColor[pR].b, LED::State.CurrentBrightness[pR], false); // paint the right front
            if (!movingL && !movingR) S.paramA++;                       // both settled - advance the fill front
        } else {                                                         // fill reached the ends of the COM zone
            APP::updDeltaColors(); S.phase = 4; S.paramA = 0;           // move on to the global normalise phase
        }
        LED::Show();                                                    // push this frame to the strip
        return;                                                          // done for this tick
    }

    if (phase == 4) {                                                  // global normalise-to-100% phase
        bool mainBusy = false;                                          // true while any LED is still settling
        const int limit = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count

        for (int i = 0; i < limit; i++) {                                // walk every real LED
            if (LED::TG_BRIGHTNESS_ToStoredColor(i, LED::getLuxBrightness(LED::State.StoredBrightness[i]), brInc)) { // step brightness toward its true target
                mainBusy = true;                                         // still settling
            }
        }
        if (!mainBusy) {                                                 // every LED has settled
            APP::updDeltaColors(); S.phase = SCHED::TASK_DONE;          // mark this sub-effect as complete
        }
        else { LED::Show(); }                                            // still settling - push this frame
    }
}

/**
 * TV-on effect 9: TV strip sweeps center-to-edges, then waits for HB's
 * quad-expand (T_EFFECT_H_QuadPoint) to pass its expand phase, then room
 * zones normalise. HB driven inline.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_9_QuadPointHB(SCHED::TaskId tID) {              // TV-on effect 9: TV strip sweeps center-to-edges, waits for HB
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase      = S.phase;                                    // current sub-phase
    const int brInc      = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int animDelay  = LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS); // lux-adapted per-tick delay
    const int tvCount    = LED_START_I_COM;                             // TV-ring LED count (== start index of COM zone)

    if (phase == 1) {                                                  // TV center-to-edges sweep phase
        bool moving = false;                                            // true while either sweep front is still moving
        int ta = S.paramA, tvMid = tvCount >> 1;                        // current sweep progress, TV ring midpoint

        if (ta <= tvMid) {                                               // sweep still within the ring
            int pL = (tvMid - 1) - ta, pR = tvMid + ta;                 // this tick's left/right sweep-front pixels
            int pixels[] = { pL, pR };                                   // both fronts together

            for (int i = 0; i < 2; i++) {                                 // walk both sweep fronts
                int p = pixels[i];                                       // this front's real index
                if (p >= 0 && p < tvCount) {                              // still within the TV ring's bounds
                    if (LED::TG_BRIGHTNESS_ToStoredColor(p, LED::getLuxBrightness(LED::State.StoredBrightness[p]), brInc, false)) { // step brightness toward true target
                        moving = true;                                    // still moving
                    }
                }
            }
            if (!moving && ta < tvMid) { APP::updDeltaColors(); S.paramA++; moving = true; } // both settled - advance the sweep, force one more tick
        }

        if (moving) {                                                    // sweep still animating
            SCHED::SetInterval(tID, SCHED::Unit::MS, animDelay);        // schedule the next tick at the normal cadence
        } else {                                                         // sweep fully complete
            APP::updDeltaColors();                                       // push the updated colors to the app
            S.phase = 2; S.paramA = 0;                                   // move on to the wait-for-HB phase
            SCHED::SetInterval(tID, SCHED::Unit::MS, 0);                 // run the next phase immediately
        }
        return;                                                          // done for this tick
    }

    if (phase == 2) {                                                  // wait for the TV ring to fully settle AND HB to reach its expand phase
        bool tvDone = true;                                              // true once the TV ring has settled
        for (int i = 0; i < tvCount; i++) {                              // walk every TV-ring LED
            if (LED::TG_BRIGHTNESS_ToStoredColor(i, LED::getLuxBrightness(LED::State.StoredBrightness[i]), brInc, false)) { // step brightness toward true target
                tvDone = false;                                          // still settling
            }
        }

        if (tvDone && HB::State.Phase >= 2) {                           // TV settled AND HB's quad-expand has moved past phase 1
            APP::updDeltaColors(); S.phase = 3;                          // move on to the room-zones normalise phase
        }
        LED::Show();                                                    // push this frame to the strip
        return;                                                          // done for this tick
    }

    if (phase == 3) {                                                  // room-zones (COM/UCOM/BED/LAMP) normalise phase
        bool roomBusy = false;                                          // true while any room-zone LED is still settling
        for (int i = tvCount; i < (LED_NUM - LED_HB_NUM_FAKE); i++) {  // walk every real LED outside the TV ring
            if (LED::TG_BRIGHTNESS_ToStoredColor(i, LED::getLuxBrightness(LED::State.StoredBrightness[i]), brInc, false)) { // step brightness toward true target
                roomBusy = true;                                        // still settling
            }
        }
        if (!roomBusy) {                                                 // every room-zone LED has settled
            APP::updDeltaColors(); S.phase = SCHED::TASK_DONE;          // mark this sub-effect as complete
        }
        LED::Show();                                                    // push this frame to the strip
    }
}

/**
 * TV-on effect 10: liquid fill - all zones rise floor to ceiling
 * (LAMP, BED, UCOM, COM, TV bottom row, TV sides row-by-row, TV top row),
 * then a final colour-sync pass. HB driven inline by T_EFFECT_H_FadeOn.
 *
 * TV physical layout (LED_TV_NUM = 30):
 *   10 11 12 13 14  15 16 17 18 19   <- top row
 *   09                          20
 *   08                          21
 *   07                          22   <- sides
 *   06                          23
 *   05                          24
 *   04 03 02 01 00  29 28 27 26 25   <- bottom row
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_10_LiquidFill(SCHED::TaskId tID) {              // TV-on effect 10: liquid fill rising floor-to-ceiling by zone
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int inc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

    #define FADE_LEDS(idxArr, cnt, busyFlag) /* fades a list of LEDs to their stored brightness */ \
        for (int _i = 0; _i < (cnt); _i++) { /* every LED of the list */ \
            int _l = (idxArr)[_i]; /* logical LED number */ \
            int _br = LED::getLuxBrightness(LED::State.StoredBrightness[_l]); /* target, adjusted to room light */ \
            if (LED::TG_BRIGHTNESS(_l, _br, inc, false)) { /* one step, true while still moving */ \
                LED::setPixel(_l, LED::State.StoredColor[_l].r, LED::State.StoredColor[_l].g, \
                             LED::State.StoredColor[_l].b, LED::State.CurrentBrightness[_l], false); /* draw it at the new brightness */ \
                (busyFlag) = true; /* the zone is not finished yet */ \
            } \
        }
    // Local macro: fades every LED in idxArr toward its lux-adjusted stored
    // brightness, sets busyFlag if any of them moved. Kept local (#undef'd
    // below) since each liquid-fill zone below needs the identical loop
    // body with only the index array/count changing.

    if (S.phase == 1) {                                                // LAMP zone rising
        int idx[LED_LAMP_NUM];                                          // LAMP zone's real indices
        for (int i = 0; i < LED_LAMP_NUM; i++) idx[i] = LED_START_I_LAMP + i; // build the index array
        bool busy = false;                                              // whether any LAMP LED is still moving
        FADE_LEDS(idx, LED_LAMP_NUM, busy);                             // fade the whole zone
        if (!busy) { APP::updDeltaColors(); S.phase = 2; }              // zone settled - move to BED
        else LED::Show();                                                // still moving - push this frame
        return;                                                          // done for this tick
    }

    if (S.phase == 2) {                                                // BED zone rising
        int idx[LED_BED_NUM];                                           // BED zone's real indices
        for (int i = 0; i < LED_BED_NUM; i++) idx[i] = LED_START_I_BED + i; // build the index array
        bool busy = false;                                              // whether any BED LED is still moving
        FADE_LEDS(idx, LED_BED_NUM, busy);                              // fade the whole zone
        if (!busy) { APP::updDeltaColors(); S.phase = 3; }              // zone settled - move to UCOM
        else LED::Show();                                                // still moving - push this frame
        return;                                                          // done for this tick
    }

    if (S.phase == 3) {                                                // UCOM zone rising
        int idx[LED_UCOM_NUM];                                          // UCOM zone's real indices
        for (int i = 0; i < LED_UCOM_NUM; i++) idx[i] = LED_START_I_UCOM + i; // build the index array
        bool busy = false;                                              // whether any UCOM LED is still moving
        FADE_LEDS(idx, LED_UCOM_NUM, busy);                             // fade the whole zone
        if (!busy) { APP::updDeltaColors(); S.phase = 4; }              // zone settled - move to COM
        else LED::Show();                                                // still moving - push this frame
        return;                                                          // done for this tick
    }

    if (S.phase == 4) {                                                // COM zone rising
        int idx[LED_COM_NUM];                                           // COM zone's real indices
        for (int i = 0; i < LED_COM_NUM; i++) idx[i] = LED_START_I_COM + i; // build the index array
        bool busy = false;                                              // whether any COM LED is still moving
        FADE_LEDS(idx, LED_COM_NUM, busy);                              // fade the whole zone
        if (!busy) { APP::updDeltaColors(); S.phase = 5; }              // zone settled - move to the TV bottom row
        else LED::Show();                                                // still moving - push this frame
        return;                                                          // done for this tick
    }

    if (S.phase == 5) {                                                // TV bottom row rising
        const int idx[] = { LED::TV(0), LED::TV(1), LED::TV(2), LED::TV(3), LED::TV(4), // left and right part of the first side
                             LED::TV(25), LED::TV(26), LED::TV(27), LED::TV(28), LED::TV(29) }; // the bottom row's 10 real indices
        bool busy = false;                                              // whether any bottom-row LED is still moving
        FADE_LEDS(idx, 10, busy);                                       // fade the bottom row
        if (!busy) {                                                     // row settled
            APP::updDeltaColors();                                       // push the updated colors to the app
            S.phase = 6; S.paramA = 0;                                   // move on to the TV side rows
        } else LED::Show();                                              // still moving - push this frame
        return;                                                          // done for this tick
    }

    if (S.phase == 6) {                                                // TV side rows rising, one row-pair per tick
        const int sideRows = 5;                                         // number of side rows per side
        if (S.paramA < sideRows) {                                      // more side rows to rise
            const int idx[] = { LED::TV(5 + S.paramA), LED::TV(24 - S.paramA) }; // this row's left/right pixels
            bool busy = false;                                          // whether either side pixel is still moving
            FADE_LEDS(idx, 2, busy);                                    // fade this row pair
            if (!busy) {                                                 // row settled
                APP::updDeltaColors();                                   // push the updated colors to the app
                S.paramA++;                                              // move up to the next row pair
            } else LED::Show();                                          // still moving - push this frame
        } else {                                                         // every side row has risen
            S.phase = 7; S.paramA = 0;                                   // move on to the TV top row
        }
        return;                                                          // done for this tick
    }

    if (S.phase == 7) {                                                // TV top row rising
        int idx[10];                                                    // top row's 10 real indices
        for (int i = 0; i < 10; i++) idx[i] = LED::TV(10 + i);          // build the index array
        bool busy = false;                                              // whether any top-row LED is still moving
        FADE_LEDS(idx, 10, busy);                                       // fade the top row
        if (!busy) { APP::updDeltaColors(); S.phase = 8; }              // row settled - move to the final colour-sync pass
        else LED::Show();                                                // still moving - push this frame
        return;                                                          // done for this tick
    }

    if (S.phase == 8) {                                                // final colour-sync pass across every real LED
        const int maxLeds = LED_NUM - LED_HB_NUM_FAKE;                  // total real (non-HB) LED count
        bool changed = false;                                           // whether any LED is still transitioning color
        for (int i = 0; i < maxLeds; i++) {                              // walk every real LED
            if (LED::TG_TEMPCOLOR(i,
                    LED::State.StoredColor[i].r, LED::State.StoredColor[i].g, LED::State.StoredColor[i].b, inc)) { // step its color toward the stored value
                LED::setPixel(i,
                    LED::State.TargetColor[i].r, LED::State.TargetColor[i].g, LED::State.TargetColor[i].b,
                    LED::State.CurrentBrightness[i], false);            // paint with the interpolated color
                changed = true;                                          // still transitioning
            }
        }
        if (changed) { LED::Show(); }                                    // still transitioning - push this frame
        else          {                                                  // every LED's color has converged
            APP::updDeltaColors(); S.phase = SCHED::TASK_DONE;          // mark this sub-effect as complete
        }
        return;                                                          // done for this tick
    }

    #undef FADE_LEDS                                                  // the helper macro ends here
}

/**
 * TV-on effect 11: pixel boot sequence - LED::State.PixelOrder[] reveals LEDs
 * one at a time in random order, then a colour-sync pass. HB driven inline
 * by T_EFFECT_H_FadeOn.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_ON_11_PixelBoot(SCHED::TaskId tID) {               // TV-on effect 11: random-order pixel-by-pixel boot reveal
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int maxLeds = LED_NUM - LED_HB_NUM_FAKE;                     // total real (non-HB) LED count
    const int inc     = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment

    if (S.phase == 1) {                                                // pixel-reveal phase
        if (S.paramA < maxLeds) {                                       // more LEDs left to reveal
            int l        = LED::State.PixelOrder[S.paramA];             // next LED index, in shuffled order
            int targetBr = LED::getLuxBrightness(LED::State.StoredBrightness[l]); // this LED's lux-adjusted target brightness
            bool fading  = LED::TG_BRIGHTNESS(l, targetBr, inc, false); // step toward the target

            if (fading) {                                                // still ramping up
                LED::setPixel(l, LED::State.StoredColor[l].r, LED::State.StoredColor[l].g, LED::State.StoredColor[l].b,
                             LED::State.CurrentBrightness[l], false);   // paint at the current stepped brightness
            } else {                                                     // this LED has reached its target
                APP::updDeltaColors();                                   // push the updated colors to the app
                S.paramA++;                                              // move on to the next LED in the shuffled order
            }
            LED::Show();                                                // push this frame to the strip
        } else {                                                         // every LED has been revealed
            S.phase = 2; S.paramA = 0; S.paramB = 0;                     // move on to the colour-sync phase
        }
        return;                                                          // done for this tick
    }

    if (S.phase == 2) {                                                // colour-sync phase
        bool changed = false;                                           // whether any LED is still transitioning color
        for (int i = 0; i < maxLeds; i++) {                              // walk every real LED
            if (LED::TG_TEMPCOLOR(i, LED::State.StoredColor[i].r, LED::State.StoredColor[i].g, LED::State.StoredColor[i].b, inc)) { // step its color toward the stored value
                LED::setPixel(i, LED::State.TargetColor[i].r, LED::State.TargetColor[i].g, LED::State.TargetColor[i].b,
                             LED::State.CurrentBrightness[i], false);   // paint with the interpolated color
                changed = true;                                          // still transitioning
            }
        }
        if (changed) { LED::Show(); }                                    // still transitioning - push this frame
        else          {                                                  // every LED's color has converged
            APP::updDeltaColors(); S.phase = SCHED::TASK_DONE;          // mark this sub-effect as complete
        }
        return;                                                          // done for this tick
    }
}

/* * * * * * * * * * * * * * * * * * * * * * * * */
/* TV ON HB HELPERS  * * * * * * * * * * * * * * */
/* * * * * * * * * * * * * * * * * * * * * * * * */

/**
 * HB on-transition helper - plain linear fade-in 0 -> EEPROM target.
 * Respects EE_HB_DUAL_COLOR. Used by EE_TV_ON_HB_EFF = 0 (default).
 *
 * @param tID Unused - present for call-site symmetry with the other HB helpers.
 * @returns void — paints one frame and updates HB::State.Phase as a side effect.
 */
void T_EFFECT_H_FadeOn(SCHED::TaskId tID) {                         // HB helper: plain linear fade-in to target
    (void)tID;                                                         // unused parameter, silence the warning
    const uint8_t inc      = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const bool    dual     = EE::Get(EE_HB_DUAL_COLOR);                // whether HB dual-colour is configured
    const int     targetBr = LED::getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // HB's lux-adjusted target brightness
    const int     halfPt   = LED_HB_LEFT_NUM;                           // HB's real physical center, for the dual-colour split
    bool          busy     = false;                                     // true while any HB pixel is still ramping

    for (int i = 0; i < LED_HB_NUM; i++) {                              // walk every virtual HB pixel
        int ledIdx = LED::HB(i);                                        // resolve to a real pixel index
        if (LED::TG_BRIGHTNESS(ledIdx, targetBr, inc, false)) {        // step brightness toward the target
            uint8_t r, g, b;                                             // this pixel's resolved color
            if (dual) {                                                  // HB dual-colour is on
                int ref = (i < halfPt) ? LED::UCOM(0) : LED::UCOM(1);   // left half uses UCOM(0), right half UCOM(1)
                r = LED::State.StoredColor[ref].r; g = LED::State.StoredColor[ref].g; b = LED::State.StoredColor[ref].b; // pull the color from that context LED
            } else {                                                     // single-colour HB
                r = LED::State.StoredColor[LED_START_I_HB].r;         // red of the shared HeartBeat colour
                g = LED::State.StoredColor[LED_START_I_HB].g;         // green of the shared HeartBeat colour
                b = LED::State.StoredColor[LED_START_I_HB].b;           // pull the single stored HB color
            }
            LED::setPixel(ledIdx, r, g, b, LED::State.CurrentBrightness[ledIdx], false); // paint this pixel at its current stepped brightness
            busy = true;                                                 // still ramping
        }
    }

    if (!busy) {                                                        // every HB pixel has reached its target
        APP::updDeltaColors();                                          // push the final colors to the app
        HB::State.Phase = SCHED::TASK_DONE;                             // mark the HB side as complete
    }
}

/**
 * HB on-transition helper - center-outward bloom (+50%) then settle to
 * 100% EEPROM target. Used by effects 2, 3, 4/5, 6/7. The bloom pivots on
 * HB's real physical center (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM); each arm
 * stops independently once its own (unequal) length is covered.
 *
 * @param tID Unused - present for call-site symmetry with the other HB helpers.
 * @returns void — paints one frame and updates HB::State.Phase as a side effect.
 */
void T_EFFECT_H_CenterBloom(SCHED::TaskId tID) {                    // HB helper: center-outward bloom then settle
    (void)tID;                                                         // unused parameter, silence the warning
    const uint8_t inc     = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int     hbHalfL = LED_HB_LEFT_NUM;                           // HB left-arm pixel count from its real center
    const int     hbHalfR = LED_HB_RIGHT_NUM;                          // HB right-arm pixel count from its real center
    const int     hbSteps = (hbHalfL > hbHalfR) ? hbHalfL : hbHalfR;   // bloom far enough to cover whichever arm is longer

    if (HB::State.Phase == 1) {                                        // bloom-outward phase
        if (HB::State.ParamA < hbSteps) {                               // bloom hasn't reached both edges yet
            bool active = false;                                        // true while either front is still moving
            const int bloom = (LED::getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]) * 15) / 10; // +50% bloom target

            if (HB::State.ParamA < hbHalfL) {                            // left front still has a pixel at this step
                int idxL = LED::HB(hbHalfL - 1 - HB::State.ParamA);      // left bloom front's real index
                if (LED::TG_BRIGHTNESS_ToTargetColor(idxL, bloom, inc, false)) { // step brightness toward the bloom target
                    active = true;                                        // still blooming
                }
            }
            if (HB::State.ParamA < hbHalfR) {                            // right front still has a pixel at this step
                int idxR = LED::HB(hbHalfL + HB::State.ParamA);          // right bloom front's real index
                if (LED::TG_BRIGHTNESS_ToTargetColor(idxR, bloom, inc, false)) { // step brightness toward the bloom target
                    active = true;                                        // still blooming
                }
            }

            if (!active) HB::State.ParamA++;                            // both settled - advance the bloom outward
        } else {                                                         // bloom has reached both edges
            APP::updDeltaColors();                                      // push the updated colors to the app
            HB::State.Phase = 2; HB::State.ParamA = 0;                   // move on to the settle-to-100% phase
        }
        return;                                                          // done for this tick
    }

    if (HB::State.Phase == 2) {                                        // settle-to-100% phase
        const int target = LED::getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // true target brightness
        bool busy = false;                                              // true while any HB pixel is still settling

        for (int i = 0; i < LED_HB_NUM; i++) {                          // walk every virtual HB pixel
            int ledIdx = LED::HB(i);                                    // resolve to a real pixel index
            if (LED::TG_BRIGHTNESS_ToCurrentColor(ledIdx, target, inc, false)) { // step brightness down from the +50% bloom
                busy = true;                                             // still settling
            }
        }
        if (!busy) {                                                     // every HB pixel has settled
            APP::updDeltaColors();                                       // push the final colors to the app
            HB::State.Phase = SCHED::TASK_DONE;                          // mark the HB side as complete
        }
    }
}

/**
 * HB on-transition helper - sequential linear sweep from pixel 0 upward,
 * then settle. Used by effect 8 (ComEffect).
 *
 * @param tID Unused - present for call-site symmetry with the other HB helpers.
 * @returns void — updates HB::State.Phase as a side effect.
 */
void T_EFFECT_H_LinearSweep(SCHED::TaskId tID) {                    // HB helper: sequential linear sweep then settle
    (void)tID;                                                         // unused parameter, silence the warning
    const uint8_t inc    = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int     target = LED::getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // HB's lux-adjusted target brightness

    if (HB::State.Phase == 1) {                                        // sweep phase
        if (HB::State.ParamA < LED_HB_NUM) HB::State.ParamA++;         // advance the sweep front
        bool active = false;                                            // true while any swept pixel is still moving

        for (int i = 0; i < HB::State.ParamA; i++) {                    // walk every pixel behind the sweep front
            int p = LED::HB(i);                                         // resolve to a real pixel index
            if (LED::TG_BRIGHTNESS_ToTargetColor(p, target, inc, false)) { // step brightness toward the target
                active = true;                                           // still moving
            }
        }
        if (HB::State.ParamA >= LED_HB_NUM && !active) {                // sweep reached the end AND settled
            APP::updDeltaColors();                                      // push the updated colors to the app
            HB::State.Phase = 2;                                        // move on to the settle-to-target phase
        }
        return;                                                          // done for this tick
    }

    if (HB::State.Phase == 2) {                                        // settle-to-target phase
        bool busy = false;                                              // true while any HB pixel is still settling
        for (int i = 0; i < LED_HB_NUM; i++) {                          // walk every virtual HB pixel
            int p = LED::HB(i);                                         // resolve to a real pixel index
            if (LED::TG_BRIGHTNESS_ToCurrentColor(p, target, inc, false)) { // step brightness toward the target
                busy = true;                                             // still settling
            }
        }
        if (!busy) {                                                     // every HB pixel has settled
            APP::updDeltaColors();                                       // push the final colors to the app
            HB::State.Phase = SCHED::TASK_DONE;                          // mark the HB side as complete
        }
    }
}

/**
 * HB on-transition helper - quad-anchor expansion from 4 strip points,
 * then settle. Used by effect 9 (QuadPointHB). The 4 anchors are placed
 * 2-per-arm, each centered on half its OWN arm's length
 * (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM) - HB's real physical center, not a
 * naive quarter of the raw 178-length virtual index - the same
 * convention every other center-aware HB effect already follows (dual-
 * colour split, FromMiddle, CenterBloom, the mirror sweeps). Before this,
 * QuadPoint was the one HB effect still quartering the strip as if it
 * were symmetric, placing its anchors at 22/66/110/154 regardless of the
 * true 81/97 split.
 *
 * The expansion head advances by exactly one offset every tick,
 * unconditional on convergence, while still repainting every offset it
 * has already passed each tick (mirrors Motion.cpp's Cascade effect) so
 * every pixel gets several ticks of gradual fade-in as the front sweeps
 * past it. An earlier version advanced the head by 4 offsets per settled
 * step for speed - correctly faster, but visibly jumpy (4 pixels' worth
 * of front popping in together each visible step, confirmed - "skip to
 * hard"). This gets both: a smooth constant-speed sweep AND roughly the
 * same total duration, since the head no longer waits for full
 * convergence before moving on - only the final catch-up (once the head
 * reaches reach) still waits for every touched pixel to actually finish.
 * Each arm gets its own reach (reachL/reachR, since segL/segR now
 * differ) - reach = (seg>>1)+1, not seg>>1, for the same integer-
 * truncation reason as before: the plain half would strand each arm's
 * own last pixel (a left-arm anchor never quite reaching index 80, a
 * right-arm anchor never quite reaching index 177). The shared head
 * still runs to max(reachL, reachR); once a given tick's offset exceeds
 * one arm's own reach, that arm's two anchors are simply excluded from
 * that tick (masked to -1, caught by the existing bounds check) while
 * the other arm keeps going until it too is done.
 *
 * @param tID Unused - present for call-site symmetry with the other HB helpers.
 * @returns void — updates HB::State.Phase as a side effect.
 */
void T_EFFECT_H_QuadPoint(SCHED::TaskId tID) {                      // HB helper: quad-anchor expansion then settle
    (void)tID;                                                         // unused parameter, silence the warning
    const uint8_t inc     = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int     hbTotal = LED_HB_NUM;                                 // total virtual HB pixel count
    const int     hbHalfL = LED_HB_LEFT_NUM;                            // HB's real physical center - left arm length (81)
    const int     hbHalfR = LED_HB_RIGHT_NUM;                           // HB's real physical center - right arm length (97)

    const int     segL    = hbHalfL >> 1;                               // left arm split into 2 halves (40)
    const int     segR    = hbHalfR >> 1;                               // right arm split into 2 halves (48)
    const int     reachL  = (segL >> 1) + 1;                            // left-arm anchors' reach (see doc comment)
    const int     reachR  = (segR >> 1) + 1;                            // right-arm anchors' reach
    const int     reach   = reachL > reachR ? reachL : reachR;          // shared head runs until the slower (larger) arm finishes

    const int p1 = (segL * 0) + (segL >> 1);                           // left arm, first-half anchor
    const int p2 = (segL * 1) + (segL >> 1);                           // left arm, second-half anchor
    const int p3 = hbHalfL + (segR * 0) + (segR >> 1);                 // right arm, first-half anchor
    const int p4 = hbHalfL + (segR * 1) + (segR >> 1);                 // right arm, second-half anchor

    if (HB::State.Phase == 1) {                                        // expansion phase (constant-speed head, smooth per-pixel fade-in)
        const int target = LED::getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // HB's lux-adjusted target brightness
        const int headIdx = HB::State.ParamA;                           // the expansion head - one offset further every tick, no waiting
        bool active = false;                                            // true while any of the expanding pixels is still moving

        for (int i = 0; i <= headIdx && i <= reach; i++) {               // walk every offset the head has already passed
            bool inL = (i <= reachL);                                   // left-arm anchors still within their own reach this offset
            bool inR = (i <= reachR);                                   // right-arm anchors still within their own reach this offset
            int pts[] = {                                                // this offset's 8 expanding pixel positions (-1 = excluded, caught below)
                inL ? p1 - i : -1, inL ? p1 + i : -1,                 // two pixels around the first point
                inL ? p2 - i : -1, inL ? p2 + i : -1,                 // two pixels around the second point
                inR ? p3 - i : -1, inR ? p3 + i : -1,                 // two pixels around the third point
                inR ? p4 - i : -1, inR ? p4 + i : -1                  // two pixels around the fourth point
            };
            for (int j = 0; j < 8; j++) {                                 // walk each of the 8 positions
                int p = pts[j];                                          // this position's virtual index
                if (p >= 0 && p < hbTotal) {                              // still within the HB strip's bounds
                    int realIdx = LED::HB(p);                            // resolve to a real pixel index
                    if (LED::TG_BRIGHTNESS_ToTargetColor(realIdx, target, inc, false)) { // step brightness toward the target
                        active = true;                                    // still moving
                    }
                }
            }
        }

        if (headIdx < reach) {                                          // the head hasn't reached full reach yet
            HB::State.ParamA++;                                         // advance the expansion head by exactly one offset - every tick, regardless of convergence
        } else if (!active) {                                           // head is at full reach AND every touched pixel has finally converged
            HB::State.Phase = 2; HB::State.ParamA = 0;                   // move on to the settle-to-target phase
        }
        return;                                                          // done for this tick
    }

    if (HB::State.Phase == 2) {                                        // settle-to-target phase
        const int finalT = LED::getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // HB's lux-adjusted target brightness
        bool busy = false;                                              // true while any HB pixel is still settling
        for (int i = 0; i < hbTotal; i++) {                              // walk every virtual HB pixel
            int id = LED::HB(i);                                         // resolve to a real pixel index
            if (LED::TG_BRIGHTNESS_ToCurrentColor(id, finalT, inc, false)) { // step brightness toward the final target
                busy = true;                                              // still settling
            }
        }
        if (!busy) {                                                      // every HB pixel has settled
            APP::updDeltaColors();                                        // push the final colors to the app
            HB::State.Phase = SCHED::TASK_DONE;                           // mark the HB side as complete
        }
    }
}

/**
 * TV-off master task: dispatches the configured TV-off sub-effect. On
 * completion, restores MOTION::State.Status = motON, syncs the app, and
 * kills all tasks.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — advances the TV-off sequence as a side effect.
 */
void T_EFFECT_TV_OFF(SCHED::TaskId taskId) {                        // TV-off master task, dispatches the configured sub-effect
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state

    if (S.phase != SCHED::TASK_DONE) {                                // the sub-effect hasn't finished yet
        int tvEffIdx = EE::Get(EE_TV_OFF_EFF);                         // configured TV-off sub-effect index
        if (tvEffIdx < 0 || tvEffIdx >= TV_OFF_HANDLERS_COUNT) tvEffIdx = 0; // clamp to a valid handler index

        if (tvEffIdx == 4) S.paramB = 0;                                // effect 4 wants paramB=0 (countdown, no flicker)
        else if (tvEffIdx == 5) S.paramB = 1;                           // effect 5 wants paramB=1 (countdown, flicker enabled)

        DLOGV_TV("tick tvOffEff=[%d] phase=[%d] paramA=[%d] paramB=[%d]", tvEffIdx, S.phase, S.paramA, S.paramB); // verbose per-tick trace

        TV_OFF_HANDLERS[tvEffIdx](taskId);                              // dispatch to the configured TV-off sub-effect
    }

    if (S.phase == SCHED::TASK_DONE) {                                  // the sub-effect has fully completed
        DLOG_TV("T_EFFECT_TV_OFF done (effect [%d])", EE::Get(EE_TV_OFF_EFF)); // log completion
        MOTION::State.Status = motON;                                   // restore motion detection now that the TV is off
        APP::updStatus("LED::T_EFFECT_TV_OFF");                        // push the status change to the app
        APP::updDeltaColors();                                          // push the final colors to the app
        SCHED::KillAllUnlocked();                                       // clear any stray unlocked tasks
        TV::State.Transitioning = false;                                // the off-sequence is no longer in flight
    }
    else if (S.phase != SCHED::TASK_DONE) {                             // still in progress
        LED::Show();                                                    // push this frame to the strip
    }
}

/**
 * TV-off default: fades all main and HB LEDs uniformly to black.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_Default(SCHED::TaskId tID) {                   // TV-off default: fades all main and HB LEDs to black
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    bool moving = false;                                              // true while any LED is still fading

    const int inc = LED::getLuxAdaptInc(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */); // lux-adapted step increment
    const int mainLimit = LED_NUM - LED_HB_NUM_FAKE;                   // total real (non-HB) LED count

    for (int i = 0; i < mainLimit; i++) {                               // walk every real LED
        if (LED::TG_BRIGHTNESS_ToCurrentColor(i, 0, inc, false)) {     // step brightness down to black
            moving = true;                                              // still fading
        }
    }

    for (int i = 0; i < LED_HB_NUM; i++) {                              // walk every virtual HB pixel
        int idx = LED::HB(i);                                          // resolve to a real pixel index
        if (LED::TG_BRIGHTNESS_ToCurrentColor(idx, 0, inc, false)) {   // step brightness down to black
            moving = true;                                              // still fading
        }
    }

    if (moving) {                                                       // still fading
        LED::Show();                                                    // push this frame to the strip
    } else {                                                             // every LED has reached black
        S.phase = SCHED::TASK_DONE;                                     // mark this sub-effect as complete
        APP::updDeltaColors();                                          // push the final (black) colors to the app
    }
}

/**
 * TV-off effect 1: TV strip fades first (with a stepDelay pause), then
 * room zones (COM/UCOM/BED/LAMP) fade sequentially in LED::State.PixelOrder[]
 * order, each with an EE_TV_OFF_TIME pause; HB pixels track each zone's
 * progress via a proportional block.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_1_DelayWTvOff(SCHED::TaskId tID) {             // TV-off effect 1: TV fades first, then zones sequentially fade
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase = S.phase;                                        // current sub-phase
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_OFF_BR_CL_INC - now dead, see Led.cpp dynamicInc() */); // lux-adapted step increment
    const int animDelay = LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS); // lux-adapted per-tick delay
    const uint32_t stepDelay = S_TO_MS(EE::Get(EE_TV_OFF_TIME));       // configured pause between zone steps
    const int maxLeds = LED_NUM - LED_HB_NUM_FAKE;                     // total real (non-HB) LED count
    const int maxHbLeds = LED_HB_NUM;                                  // total virtual HB pixel count

    if (phase == 1) {                                                  // TV-ring fade phase
        bool tvMoving = false;                                          // true while any TV-ring LED is still fading

        for (int i = 0; i < LED_TV_NUM; i++) {                          // walk every TV-ring LED
            int l = LED::TV(i);                                        // resolve to a real pixel index
            if (LED::TG_BRIGHTNESS_ToCurrentColor(l, 0, brInc, false)) { // step brightness down to black
                tvMoving = true;                                         // still fading
            }
        }

        if (tvMoving) {                                                  // TV ring still fading
            SCHED::SetInterval(tID, SCHED::Unit::MS, animDelay);        // schedule the next tick at the normal cadence
        } else {                                                         // TV ring fully faded
            APP::updDeltaColors();                                       // push the updated colors to the app
            S.phase = 2; S.paramA = 0;                                   // move on to the zone-by-zone fade
            HB::State.ParamA = 0; HB::State.Phase = 0;                   // reset HB's own progress tracking
            SCHED::SetInterval(tID, SCHED::Unit::MS, stepDelay);        // pause before the first zone starts
        }
        return;                                                          // done for this tick
    }

    if (phase >= 2 && phase <= 5) {                                     // zone-by-zone fade phases (COM/UCOM/BED/LAMP)
        if (S.paramA < maxLeds) {                                        // more LEDs left in shuffled order to check
            bool moving = false;                                        // whether this tick's LED (or its HB block) moved
            const int l = LED::State.PixelOrder[S.paramA];              // next LED index, in shuffled order

            int lZone = (l < LED_TV_NUM) ? 1 :                        // zone of this LED: 1 = TV
                        (l < LED_TV_NUM + LED_COM_NUM) ? 2 :          // 2 = COM
                        (l < LED_TV_NUM + LED_COM_NUM + LED_UCOM_NUM) ? 3 : // 3 = UCOM, 4 = BED, 5 = LAMP
                        (l < LED_TV_NUM + LED_COM_NUM + LED_UCOM_NUM + LED_BED_NUM) ? 4 : 5; // which zone this LED belongs to

            if (lZone == phase) {                                        // this LED belongs to the zone currently fading
                if (LED::TG_BRIGHTNESS(l, 0, brInc, false)) {           // step brightness down to black
                    LED::setPixel(l, LED::State.CurrentColor[l].r, LED::State.CurrentColor[l].g, LED::State.CurrentColor[l].b, LED::State.CurrentBrightness[l], true); // paint at its current stepped brightness
                    moving = true;                                       // still fading
                }

                int hbCountForZone = round((float)LED_HB_NUM / (maxLeds - LED_TV_NUM)); // proportional HB pixel count per main LED
                int hbStart = HB::State.ParamA * hbCountForZone;         // this LED's HB block start index
                int hbEnd = (HB::State.ParamA == maxLeds - 1) ? maxHbLeds : (hbStart + hbCountForZone); // this LED's HB block end index
                if (hbEnd > maxHbLeds) hbEnd = maxHbLeds;                 // clamp to the HB strip's bounds

                for (int i = hbStart; i < hbEnd; i++) {                   // walk this LED's proportional HB block
                    int hbIdx = LED::HB(LED::State.HeartbeatOrder[i]);   // resolve via the shuffled HB order
                    if (LED::TG_BRIGHTNESS(hbIdx, 0, brInc, false)) {    // step brightness down to black
                        LED::setPixel(hbIdx, LED::State.CurrentColor[hbIdx].r, LED::State.CurrentColor[hbIdx].g, LED::State.CurrentColor[hbIdx].b, LED::State.CurrentBrightness[hbIdx], true); // paint at its current stepped brightness
                        moving = true;                                    // still fading
                    }
                }

                if (moving) {                                             // this LED (or its HB block) still fading
                    SCHED::SetInterval(tID, SCHED::Unit::MS, animDelay); // schedule the next tick at the normal cadence
                } else {                                                  // this LED and its HB block are fully faded
                    APP::updDeltaColors();                                 // push the updated colors to the app
                    S.paramA++;                                           // move on to the next LED in shuffled order
                    HB::State.ParamA++;                                   // advance the HB block index too
                    SCHED::SetInterval(tID, SCHED::Unit::MS, stepDelay); // pause before the next LED starts
                }
            } else {                                                     // this LED belongs to a different (not-yet-active) zone
                S.paramA++;                                              // skip it, move to the next LED in shuffled order
                SCHED::SetInterval(tID, SCHED::Unit::MS, 0);             // no pause needed for a skip
            }
        } else {                                                         // every LED in shuffled order has been checked
            S.paramA = 0; S.phase++;                                     // reset progress, move to the next zone
            if (S.phase > 5) {                                            // every zone has been processed
                S.phase = SCHED::TASK_DONE;                               // mark this sub-effect as complete
            }
        }
    }
}

/**
 * TV-off effect 2: sequential "domino" shutdown of every LED in
 * LED::State.PixelOrder[] order, each with a proportional HB block, waiting
 * EE_TV_OFF_TIME between each.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_2_DelayAll(SCHED::TaskId tID) {                // TV-off effect 2: sequential domino shutdown of every LED
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int totalLeds = LED_NUM - LED_HB_NUM_FAKE;                   // total real (non-HB) LED count
    const int maxHbLeds = LED_HB_NUM;                                  // total virtual HB pixel count
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_OFF_BR_CL_INC - now dead, see Led.cpp dynamicInc() */); // lux-adapted step increment
    const int animDelay = LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS); // lux-adapted per-tick delay
    const uint32_t nextLedDelay = S_TO_MS(EE::Get(EE_TV_OFF_TIME));    // configured pause between LEDs

    if (S.phase == 1) {                                                // domino-shutdown phase
        if (S.paramA < totalLeds) {                                     // more LEDs left in shuffled order
            bool moving = false;                                        // whether this LED (or its HB block) moved
            const int l = LED::State.PixelOrder[S.paramA];              // next LED index, in shuffled order

            if (LED::TG_BRIGHTNESS_ToCurrentColor(l, 0, brInc, false)) { // step brightness down to black
                moving = true;                                           // still fading
            }

            const float hbRatio = (float)maxHbLeds / totalLeds;         // proportional HB pixels per main LED
            int hbStart = round(S.paramA * hbRatio);                    // this LED's HB block start index
            int hbEnd = round((S.paramA + 1) * hbRatio);                // this LED's HB block end index

            if (S.paramA == totalLeds - 1) hbEnd = maxHbLeds;           // last LED gets any HB remainder
            if (hbEnd > maxHbLeds) hbEnd = maxHbLeds;                    // clamp to the HB strip's bounds

            for (int i = hbStart; i < hbEnd; i++) {                      // walk this LED's proportional HB block
                int hbIdx = LED::HB(LED::State.HeartbeatOrder[i]);      // resolve via the shuffled HB order
                if (LED::TG_BRIGHTNESS_ToCurrentColor(hbIdx, 0, brInc, false)) { // step brightness down to black
                    moving = true;                                       // still fading
                }
            }

            if (moving) {                                                // this LED (or its HB block) still fading
                SCHED::SetInterval(tID, SCHED::Unit::MS, animDelay);    // schedule the next tick at the normal cadence
            } else {                                                     // this LED and its HB block are fully faded
                APP::updDeltaColors();                                   // push the updated colors to the app
                S.paramA++;                                              // move on to the next LED in shuffled order
                SCHED::SetInterval(tID, SCHED::Unit::MS, nextLedDelay); // pause before the next LED starts
            }
        } else {                                                         // every LED has been shut down
            S.phase = SCHED::TASK_DONE;                                  // mark this sub-effect as complete
            APP::updDeltaColors();                                       // push the final (black) colors to the app
        }
    }
}

/**
 * TV-off effect 3: zone-by-zone symmetric shutdown (TV/COM/UCOM/BED/LAMP)
 * with HB pixels mirrored center-out per zone, pausing EE_TV_OFF_TIME
 * between zones. HB's block-per-zone split is computed separately for
 * each arm from its own real length (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM),
 * since the two arms aren't the same length.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_3_SlowTvSequential(SCHED::TaskId tID) {        // TV-off effect 3: zone-by-zone symmetric shutdown with pauses
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase = S.phase;                                        // current sub-phase (1=TV, 2=COM, 3=UCOM, 4=BED, 5=LAMP)
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_OFF_BR_CL_INC - now dead, see Led.cpp dynamicInc() */); // lux-adapted step increment
    const int animDelay = LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS); // lux-adapted per-tick delay
    const uint32_t stepDelay = S_TO_MS(EE::Get(EE_TV_OFF_TIME));       // configured pause between zones

    if (phase >= 1 && phase <= 5) {                                    // one zone's shutdown per phase
        bool moving = false;                                            // true while any LED in this zone is still fading
        int mI = 0;                                                      // this zone's LED count

        switch (phase) {                                                 // resolve this zone's LED count
            case 1: mI = LED_TV_NUM;   break;                         // TV zone
            case 2: mI = LED_COM_NUM;  break;                         // COM zone
            case 3: mI = LED_UCOM_NUM; break;                         // UCOM zone
            case 4: mI = LED_BED_NUM;  break;                         // BED zone
            case 5: mI = LED_LAMP_NUM; break;                         // LAMP zone
        }

        for (int i = 0; i < mI; i++) {                                   // walk every LED in this zone
            int l;                                                       // this LED's real index
            if      (phase == 1) l = LED::TV(i);                      // pixel in the TV zone
            else if (phase == 2) l = LED::COM(i);                     // pixel in the COM zone
            else if (phase == 3) l = LED::UCOM(i);                    // pixel in the UCOM zone
            else if (phase == 4) l = LED::BED(i);                     // pixel in the BED zone
            else                l = LED::LAMP(i);                     // pixel in the LAMP zone

            if (LED::TG_BRIGHTNESS_ToCurrentColor(l, 0, brInc, false)) { // step brightness down to black
                moving = true;                                           // still fading
            }
        }

        const float hbPerZoneL = (float)LED_HB_LEFT_NUM  / 5.0f;         // HB pixels allotted per zone, left arm (5 zones total)
        const float hbPerZoneR = (float)LED_HB_RIGHT_NUM / 5.0f;         // HB pixels allotted per zone, right arm (5 zones total)
        int startL = round((phase - 1) * hbPerZoneL);                    // this zone's left-arm HB block start
        int endL   = round(phase * hbPerZoneL);                          // this zone's left-arm HB block end
        int startR = round((phase - 1) * hbPerZoneR);                    // this zone's right-arm HB block start
        int endR   = round(phase * hbPerZoneR);                          // this zone's right-arm HB block end

        if (phase == 5) { endL = LED_HB_LEFT_NUM; endR = LED_HB_RIGHT_NUM; } // last zone gets any HB remainder on both arms

        for (int i = startL; i < endL; i++) {                            // walk this zone's left-arm HB block, mirrored center-out
            int hbL = LED::HB(LED_HB_LEFT_NUM - 1 - i);                   // left-mirrored HB pixel
            if (LED::TG_BRIGHTNESS_ToCurrentColor(hbL, 0, brInc, false)) { // step brightness down to black
                moving = true;                                            // still fading
            }
        }
        for (int i = startR; i < endR; i++) {                            // walk this zone's right-arm HB block, mirrored center-out
            int hbR = LED::HB(LED_HB_LEFT_NUM + i);                       // right-mirrored HB pixel
            if (LED::TG_BRIGHTNESS_ToCurrentColor(hbR, 0, brInc, false)) { // step brightness down to black
                moving = true;                                            // still fading
            }
        }

        if (moving) {                                                    // this zone still fading
                SCHED::SetInterval(tID, SCHED::Unit::MS, animDelay);    // schedule the next tick at the normal cadence
            } else {                                                     // this zone fully faded
                APP::updDeltaColors();                                   // push the updated colors to the app
                S.phase++;                                               // move on to the next zone
                SCHED::SetInterval(tID, SCHED::Unit::MS, stepDelay);    // pause before the next zone starts
            if (S.phase > 5) {                                           // every zone has been processed
                S.phase = SCHED::TASK_DONE;                              // mark this sub-effect as complete
            }
        }
        LED::Show();                                                     // push this frame to the strip
    }
}

/**
 * TV-off effects 4 & 5: countdown flicker-off (bomb/fuse). Phase 1 sets
 * the start pixel and countdown timer; phase 2 flickers the current TV
 * LED and its linked HB block until the timer expires, then moves to the
 * previous TV LED (effect 5 enables the flicker overlay via paramB=1);
 * phase 3 fades all remaining zones globally to 0.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_4_5_Countdown(SCHED::TaskId tID) {             // TV-off effects 4/5: countdown flicker-off bomb/fuse effect
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_OFF_BR_CL_INC - now dead, see Led.cpp dynamicInc() */); // lux-adapted step increment
    const int maxLeds = LED_NUM - LED_HB_NUM_FAKE;                     // total real (non-HB) LED count
    const int maxHbLeds = LED_HB_NUM;                                  // total virtual HB pixel count

    if (S.phase == 1) {                                                // setup phase (fires once)
        S.paramA = LED::TV(LED_TV_NUM - 1);                            // start at the last TV-ring pixel
        TV::State.CountdownTimer = TimeNow + S_TO_MS(EE::Get(EE_TV_OFF_TIME)); // when the next pixel goes out
        SCHED::SetInterval(tID, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // schedule the flicker phase
        S.phase = 2;                                                    // move on to the flicker/countdown phase
        return;                                                          // done for this tick
    }

    if (S.phase == 2) {                                                // flicker + countdown phase


        const float hbRatio = (float)maxHbLeds / LED_TV_NUM;            // proportional HB pixels per TV LED
        int tvIdxInZone = S.paramA - LED::TV(0);                        // current TV LED's zone-relative index
        int hbStart = round(tvIdxInZone * hbRatio);                     // this TV LED's HB block start index
        int hbEnd = round((tvIdxInZone + 1) * hbRatio);                 // this TV LED's HB block end index

        if (hbEnd > maxHbLeds) hbEnd = maxHbLeds;                        // clamp to the HB strip's bounds

        if (S.paramB == 1) {                                            // flicker overlay enabled (effect 5 only)
            uint8_t targetBr = LED::getLuxBrightness(LED::State.StoredBrightness[S.paramA]); // this pixel's lux-adjusted target brightness
            uint8_t rndBr = (uint8_t)random(2, targetBr);               // random flicker brightness below the target

            LED::setPixel(S.paramA, LED::State.StoredColor[S.paramA].r, LED::State.StoredColor[S.paramA].g, LED::State.StoredColor[S.paramA].b, rndBr, true); // flicker the TV pixel

            for (int i = hbStart; i < hbEnd; i++) {                       // walk this pixel's HB block
                int hIdx = LED::HB(i);                                // physical HB pixel
                const CRGB c = LED::State.CurrentColor[hIdx];         // its live colour - StoredColor[] only has 61 entries and must never be indexed by an HB pixel
                LED::setPixel(hIdx, c.r, c.g, c.b, rndBr, true);      // flicker in step with the TV pixel
            }
        }

        SCHED::SetInterval(tID, SCHED::Unit::MS, (uint32_t)random(30, 50)); // fast, jittered flicker cadence

        if ((int32_t)(TimeNow - TV::State.CountdownTimer) > 0) {      // this pixel's time is up (rollover-safe)
            TV::State.CountdownTimer = TimeNow + S_TO_MS(EE::Get(EE_TV_OFF_TIME)); // when the next pixel goes out

            LED::setPixel(S.paramA, LED::State.StoredColor[S.paramA].r, LED::State.StoredColor[S.paramA].g, LED::State.StoredColor[S.paramA].b, 0, true); // extinguish this TV pixel

            for (int i = hbStart; i < hbEnd; i++) {                       // walk this pixel's HB block
                LED::setPixel(LED::HB(i), 0, 0, 0, 0, true);          // its time is up, switch it off
            }

            APP::updDeltaColors();                                      // push the updated colors to the app

            if (S.paramA == LED::TV(0)) {                                // reached the first TV-ring pixel
                S.phase = 3;                                             // move on to the global fade-remaining phase
                SCHED::SetInterval(tID, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // schedule the fade phase
            } else {                                                     // more TV pixels left to extinguish
                S.paramA--;                                              // move to the previous TV pixel
            }
        }
        LED::Show();                                                     // push this frame to the strip
        return;                                                          // done for this tick
    }

    if (S.phase == 3) {                                                // global fade-remaining phase
        bool moving = false;                                            // true while any LED is still fading

        for (int i = 0; i < maxLeds; i++) {                              // walk every real LED
            if (LED::TG_BRIGHTNESS_ToCurrentColor(i, 0, brInc, false)) { // step brightness down to black
                moving = true;                                           // still fading
            }
        }

        if (moving) {                                                    // still fading
            SCHED::SetInterval(tID, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // schedule the next tick
        } else {                                                          // every LED has reached black
            S.phase = SCHED::TASK_DONE;                                  // mark this sub-effect as complete
            APP::updDeltaColors();                                       // push the final (black) colors to the app
        }
        LED::Show();                                                     // push this frame to the strip
    }
}

/**
 * TV-off effect 6: dual circular wipe on the TV ring (two points travelling
 * 180deg apart from a random offset) with HB pixels unzipping outward from
 * center in matching proportion, then a global fade of remaining zones.
 * Each HB arm unzips proportionally to its own real length
 * (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM), not a shared strip midpoint.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_6_RandomHalf(SCHED::TaskId tID) {              // TV-off effect 6: dual circular wipe on TV ring
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase = S.phase;                                        // current sub-phase
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_TV_OFF_BR_CL_INC - now dead, see Led.cpp dynamicInc() */); // lux-adapted step increment
    const int tvCount = LED_TV_NUM;                                    // total TV-ring LED count
    const int halfTv = tvCount >> 1;                                   // half the TV ring
    const int hbHalfL = LED_HB_LEFT_NUM;                                // HB left-arm pixel count from its real center
    const int hbHalfR = LED_HB_RIGHT_NUM;                               // HB right-arm pixel count from its real center

    if (phase == 1) {                                                  // offset-selection phase (fires once)
        S.paramB = random(0, halfTv);                                   // random starting offset around the ring
        S.phase = 2;                                                    // move on to the wipe phase
        return;                                                          // done for this tick
    }

    if (phase == 2) {                                                  // dual circular wipe phase
        const int ta = S.paramA;                                        // current wipe progress
        const int offset = S.paramB;                                    // this run's starting offset around the ring

        SCHED::SetInterval(tID, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS) * 2); // schedule the next tick, double the normal delay

        if (ta < halfTv) {                                               // wipe still in progress
            bool moving = false;                                         // true while any pixel in this step is still fading

            int targets[2] = {                                           // this tick's two symmetric wipe targets
                (offset - ta + tvCount) % tvCount,                    // pixel of the first runner, moving backwards
                (offset + halfTv - ta + tvCount) % tvCount            // pixel of the second runner, half a ring away
            };

            for (int i = 0; i < 2; i++) {                                 // walk both wipe targets
                int p = LED::TV(targets[i]);                             // resolve to a real pixel index
                if (LED::TG_BRIGHTNESS_ToCurrentColor(p, 0, brInc, false)) { // step brightness down to black
                    moving = true;                                        // still fading
                }
            }

            float hbRatioL = (float)hbHalfL / (float)halfTv;            // proportional HB pixels per TV-ring step, left arm
            int hbStartL = round((float)ta * hbRatioL);                  // this step's left-arm HB block start index
            int hbEndL   = round((float)(ta + 1) * hbRatioL);            // this step's left-arm HB block end index
            if (hbEndL > hbHalfL) hbEndL = hbHalfL;                      // clamp to the left arm's real length

            float hbRatioR = (float)hbHalfR / (float)halfTv;            // proportional HB pixels per TV-ring step, right arm
            int hbStartR = round((float)ta * hbRatioR);                  // this step's right-arm HB block start index
            int hbEndR   = round((float)(ta + 1) * hbRatioR);            // this step's right-arm HB block end index
            if (hbEndR > hbHalfR) hbEndR = hbHalfR;                      // clamp to the right arm's real length

            for (int i = hbStartL; i < hbEndL; i++) {                    // walk this step's left-arm HB block, mirrored center-out
                int hbL = LED::HB(hbHalfL - 1 - i);                       // left-mirrored HB pixel
                if (LED::TG_BRIGHTNESS_ToCurrentColor(hbL, 0, brInc, false)) { // step brightness down to black
                    moving = true;                                        // still fading
                }
            }
            for (int i = hbStartR; i < hbEndR; i++) {                    // walk this step's right-arm HB block, mirrored center-out
                int hbR = LED::HB(hbHalfL + i);                           // right-mirrored HB pixel
                if (LED::TG_BRIGHTNESS_ToCurrentColor(hbR, 0, brInc, false)) { // step brightness down to black
                    moving = true;                                        // still fading
                }
            }

            if (!moving)  {                                               // this wipe step fully faded
                APP::updDeltaColors();                                    // push the updated colors to the app
                S.paramA++;                                               // advance the wipe
            }
        } else {                                                          // wipe has covered the full ring
            S.phase = 3; S.paramA = 0; S.paramB = 0;                     // move on to the global fade phase
            SCHED::SetInterval(tID, SCHED::Unit::S, (uint32_t)EE::Get(EE_TV_OFF_TIME)); // pause before the global fade starts
        }
        LED::Show();                                                     // push this frame to the strip
        return;                                                          // done for this tick
    }

    if (phase == 3) {                                                  // global fade-remaining phase
        bool moving = false;                                            // true while any LED is still fading
        const int limit = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count

        for (int i = 0; i < limit; i++) {                                // walk every real LED
            if (LED::TG_BRIGHTNESS_ToCurrentColor(i, 0, brInc, false)) { // step brightness down to black
                moving = true;                                           // still fading
            }
        }

        if (moving) {                                                    // still fading
            SCHED::SetInterval(tID, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // schedule the next tick
        } else {                                                          // every LED has reached black
            APP::updDeltaColors();                                        // push the final (black) colors to the app
            S.phase = SCHED::TASK_DONE;                                   // mark this sub-effect as complete
        }
        LED::Show();                                                     // push this frame to the strip
    }
}

/**
 * TV-off effect 7: room zones fade to 0 together, then HB quad-anchors
 * retract ring-by-ring (each ring holding EE_TV_OFF_TIME before the next),
 * then the TV strip converges extremes-to-centre with the same per-pair
 * hold. Reverse mirror of T_EFFECT_TV_ON_9_QuadPointHB - anchors and
 * reach are computed identically (2-per-arm, each centered on half its
 * own arm's length via LED_HB_LEFT_NUM/RIGHT_NUM, each arm with its own
 * reach since the arms differ) so a TV-on bloom-in and TV-off retract
 * always meet at the same 4 points. This side previously still quartered
 * the raw 178-length index as if HB were symmetric (22/66/110/154, one
 * shared reach with no +1 correction) - not only did that disagree with
 * the just-fixed ON effect's anchors, its uncorrected reach also never
 * reached HB's real last pixel (index 177), leaving it stuck lit once
 * this effect finished.
 *
 * @param tID This effect's scheduler task id.
 * @returns void — paints one frame and reschedules as a side effect.
 */
void T_EFFECT_TV_OFF_7_QuadPointHB(SCHED::TaskId tID) {             // TV-off effect 7: room zones fade, HB and TV retract
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                       // this task's private scratch state
    const int phase    = S.phase;                                     // current sub-phase
    const int brInc    = LED::getLuxAdaptInc(1 /* was EE_TV_OFF_BR_CL_INC - now dead, see Led.cpp dynamicInc() */); // lux-adapted step increment
    const int animDel  = LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS); // lux-adapted per-tick delay
    const uint32_t nextDelay = S_TO_MS(EE::Get(EE_TV_OFF_TIME));       // configured pause between rings/pairs

    const int tvCount = LED_TV_NUM;                                    // total TV-ring LED count
    const int tvMid   = tvCount >> 1;                                  // midpoint of the TV ring

    const int hbTotal = LED_HB_NUM;                                    // total virtual HB pixel count
    const int hbHalfL = LED_HB_LEFT_NUM;                                // HB's real physical center - left arm length (81)
    const int hbHalfR = LED_HB_RIGHT_NUM;                               // HB's real physical center - right arm length (97)

    const int segL    = hbHalfL >> 1;                                   // left arm split into 2 halves (40)
    const int segR    = hbHalfR >> 1;                                   // right arm split into 2 halves (48)
    const int reachL  = (segL >> 1) + 1;                                // left-arm anchors' reach (matches T_EFFECT_H_QuadPoint)
    const int reachR  = (segR >> 1) + 1;                                // right-arm anchors' reach
    const int hbMaxReach = reachL > reachR ? reachL : reachR;           // shared ring range runs until the slower (larger) arm finishes

    const int p1 = (segL * 0) + (segL >> 1);                           // left arm, first-half anchor
    const int p2 = (segL * 1) + (segL >> 1);                           // left arm, second-half anchor
    const int p3 = hbHalfL + (segR * 0) + (segR >> 1);                 // right arm, first-half anchor
    const int p4 = hbHalfL + (segR * 1) + (segR >> 1);                 // right arm, second-half anchor

    if (phase == 1) {                                                  // room-zones (everything past the TV ring) fade phase
        bool moving = false;                                            // true while any room-zone LED is still fading

        for (int i = LED_START_I_COM; i < (LED_NUM - LED_HB_NUM_FAKE); i++) { // walk every real LED outside the TV ring
            if (LED::TG_BRIGHTNESS_ToCurrentColor(i, 0, brInc, false)) { // step brightness down to black
                moving = true;                                           // still fading
            }
        }

        if (moving) {                                                    // still fading
            SCHED::SetInterval(tID, SCHED::Unit::MS, animDel);          // schedule the next tick at the normal cadence
        } else {                                                          // every room-zone LED has reached black
            APP::updDeltaColors();                                       // push the updated colors to the app
            S.phase = 2; S.paramA = 0;                                   // move on to the HB retract phase
            SCHED::SetInterval(tID, SCHED::Unit::MS, 0);                 // run the next phase immediately
        }
        LED::Show();                                                     // push this frame to the strip
    }

    else if (phase == 2) {                                              // HB quad-anchor ring-by-ring retract phase
        int ring = S.paramA;                                             // current retract ring index

        if (ring <= hbMaxReach) {                                        // still retracting
            int liveRadius = hbMaxReach - ring;                          // this ring's radius, shrinking toward the anchors
            bool moving    = false;                                      // true while any of the 8 retracting pixels is still fading

            bool inL = (liveRadius <= reachL);                           // left-arm anchors only ever bloomed out to reachL
            bool inR = (liveRadius <= reachR);                           // right-arm anchors only ever bloomed out to reachR
            int pts[] = {                                                 // the 8 currently-retracting pixel positions (-1 = never part of this arm's bloom, caught below)
                inL ? p1 - liveRadius : -1, inL ? p1 + liveRadius : -1, // two pixels around the first point
                inL ? p2 - liveRadius : -1, inL ? p2 + liveRadius : -1, // two pixels around the second point
                inR ? p3 - liveRadius : -1, inR ? p3 + liveRadius : -1, // two pixels around the third point
                inR ? p4 - liveRadius : -1, inR ? p4 + liveRadius : -1 // two pixels around the fourth point
            };

            for (int i = 0; i < 8; i++) {                                  // walk each of the 8 retracting positions
                int p = pts[i];                                           // this position's virtual index
                if (p >= 0 && p < hbTotal) {                               // still within the HB strip's bounds
                    int realIdx = LED::HB(p);                             // resolve to a real pixel index
                    if (LED::TG_BRIGHTNESS_ToCurrentColor(realIdx, 0, brInc, false)) { // step brightness down to black
                        moving = true;                                     // still fading
                    }
                }
            }

            if (moving) {                                                  // this ring still fading
                SCHED::SetInterval(tID, SCHED::Unit::MS, animDel);       // schedule the next tick at the normal cadence
            } else {                                                       // this ring fully faded
                APP::updDeltaColors();                                    // push the updated colors to the app
                S.paramA++;                                               // move on to the next (smaller) ring
                SCHED::SetInterval(tID, SCHED::Unit::MS, nextDelay);     // pause before the next ring starts
            }
        } else {                                                          // every ring has retracted
            S.phase = 3; S.paramA = 0;                                    // move on to the TV strip converge phase
            SCHED::SetInterval(tID, SCHED::Unit::MS, 0);                  // run the next phase immediately
        }
        LED::Show();                                                      // push this frame to the strip
    }

    else if (phase == 3) {                                              // TV strip extremes-to-centre converge phase
        int ta = S.paramA;                                               // current converge progress

        if (ta <= tvMid) {                                                // still converging
            int pL = LED::TV(ta);                                        // left converging pixel
            int pR = LED::TV((tvCount - 1) - ta);                        // right converging pixel
            int pixels[] = {pL, pR};                                      // both pixels together
            bool moving = false;                                          // true while either pixel is still fading

            for (int i = 0; i < 2; i++) {                                  // walk both converging pixels
                int p = pixels[i];                                         // this pixel's real index
                if (LED::TG_BRIGHTNESS_ToCurrentColor(p, 0, brInc, false)) { // step brightness down to black
                    moving = true;                                          // still fading
                }
            }

            if (moving) {                                                  // this pair still fading
                SCHED::SetInterval(tID, SCHED::Unit::MS, animDel);        // schedule the next tick at the normal cadence
            } else {                                                       // this pair fully faded
                APP::updDeltaColors();                                     // push the updated colors to the app
                S.paramA++;                                                // move on to the next converging pair
                SCHED::SetInterval(tID, SCHED::Unit::MS, nextDelay);      // pause before the next pair starts
            }
        } else {                                                          // convergence reached the center
            APP::updDeltaColors();                                        // push the final (black) colors to the app
            S.phase = SCHED::TASK_DONE;                                   // mark this sub-effect as complete
        }
        LED::Show();                                                      // push this frame to the strip
    }
}

/**
 * Pushes a new on/off event into TV::State.LOG (newest at [0]).
 *
 * @param event         True for ON, false for OFF.
 * @param pinBefore     Pin value before the transition.
 * @param pinAtTrigger  Pin value at the moment of trigger.
 * @returns void — pushes into TV::State.LOG as a side effect.
 */
void LogPush(bool event, int pinBefore, int pinAtTrigger) {         // pushes a new on/off event into the TV log
    for (int i = TV_LOG_INDEX_MAX - 1; i > 0; i--) {                   // shift every entry down by one, oldest falls off the end
        TV::State.LOG[i] = TV::State.LOG[i - 1];                        // shift this entry
    }
    TV::State.LOG[0].epoch             = RTC_TimeClient.getEpochTime(); // stamp the new entry with the current epoch
    TV::State.LOG[0].Event              = event;                        // record ON/OFF
    TV::State.LOG[0].PinValueBefore    = (uint16_t)pinBefore & 0x7FFF; // reading before the change (15-bit field)
    TV::State.LOG[0].PinValueAtTrigger = pinAtTrigger;                  // record the trigger-moment pin value
}

/**
 * Handles the TV turning OFF: shuffles order arrays, resets MOTION/AM
 * state, kills all tasks, and launches T_EFFECT_TV_OFF with the
 * configured effect. Called automatically by Status().
 *
 * @returns void — launches the TV-off sequence as a side effect.
 */
void Off() {                                                         // handles TV turning off, launches T_EFFECT_TV_OFF
    LogPush(false, TV::State.PrevPinValue, TV::State.PinValue);        // record this OFF event in the log
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", "Off", "with effect [%d], delay [%lu] ms",
        EE::Get(EE_TV_OFF_EFF), (unsigned long)LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // log the transition

    LED::shuffleArray(LED::State.PixelOrder, LED_NUM - LED_HB_NUM_FAKE); // re-shuffle the main-LED order for the next sequence
    LED::shuffleArray(LED::State.HeartbeatOrder, LED_HB_NUM);          // re-shuffle the HB order for the next sequence

    MOTION::State.Status = motOFF;                                     // suspend motion detection while the TV is off (it'll be restored once the off-sequence completes)
    APP::Am.Status     = false;                                        // clear ambient mode - TV off takes precedence
    APP::updStatus("TV::Off");                                          // push the status change to the app

    HB::State.Phase   = 0; HB::State.ParamA   = 0;                     // reset HB's own scratch state
    TV::State.Transitioning = true;                                    // mark the off-sequence as now in flight

    HB::EndTask();                                                     // stop any running HB idle effect
    SCHED::KillAllUnlocked();                                          // clear any stray unlocked tasks
    DIF::AutoOff();                                                    // shut the diffuser off if no other source is active
    SCHED::TaskId newId = SCHED::AddTask("TV_Off", "T_EFFECT_TV_OFF", T_EFFECT_TV_OFF, SCHED::Unit::MS,
                            LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), 1, false); // register the off-sequence master task
    SCHED::Scratch &S = SCHED::ScratchFor(newId);                       // the new task's scratch state
    S.phase = 1; S.paramA = 0; S.paramB = 0;                            // initialize it to start at phase 1
}

/**
 * Handles the TV turning ON: prepares colours (per EE_TV_RANDOM_COLOR_START),
 * resets MOTION/AM state, kills all tasks, then launches T_EFFECT_TV_ON
 * which drives the TV sub-effect and matching HB helper in parallel each
 * tick. Called automatically by Status().
 *
 * @returns void — launches the TV-on sequence as a side effect.
 */
void On() {                                                          // handles TV turning on, launches T_EFFECT_TV_ON
    LogPush(true, TV::State.PrevPinValue, TV::State.PinValue);         // record this ON event in the log
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", "On", "with effect [%d], delay [%lu] ms",
        EE::Get(EE_TV_ON_EFF), (unsigned long)LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // log the transition
    PROFILE::Arm(PROFILE::REASON_TV_ON);                                // arm a timing-profiler window for this sequence

    LED::shuffleArray(LED::State.PixelOrder, LED_NUM - LED_HB_NUM_FAKE); // re-shuffle the main-LED order for this sequence

    const int ledlimit  = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count
    const int hbLimit   = LED_NUM_TOTAL;                                 // total LED count including HB
    const int startMode = EE::Get(EE_TV_RANDOM_COLOR_START);            // configured startup-colour mode
    const int hbHalf    = LED_HB_LEFT_NUM;                               // HB's real physical center, for the dual-colour split
    const bool hbDual    = EE::Get(EE_HB_DUAL_COLOR);                   // whether HB dual-colour is configured
    DIF_Colorx difColor;                                                  // colour to hand off to the diffuser's auto-on
    bool       haveDifColor = false;                                     // whether difColor has been resolved yet

    if (startMode == 2) {                                               // harmonious-pair random colour mode
        CHSV colorA, colorB;                                             // two harmonious HSV colours
        LED::getHarmoniousPair(colorA, colorB);                          // roll a harmonious pair

        uint8_t r1, g1, b1, r2, g2, b2;                                   // resolved RGB channels for both colours
        LED::HsvToRgb(colorA.h, r1, g1, b1);                             // convert the first colour to RGB
        LED::HsvToRgb(colorB.h, r2, g2, b2);                             // convert the second colour to RGB

        LED::setDualColorMapping(r1, g1, b1, r2, g2, b2);                // apply as the new dual-colour context
        difColor = { r1, g1, b1, r2, g2, b2 };                           // stage the same pair for the diffuser
        haveDifColor = true;                                             // mark as resolved
    }

    if (startMode == 1) {                                               // fully-random-per-LED colour mode
        uint16_t sumR = 0, sumG = 0, sumB = 0;                           // running sums, for the diffuser's average colour
        for (int i = 0; i < ledlimit; i++) {                              // walk every real LED
            const uint32_t rgb = LED::getRandomColor();                  // roll a random colour for this LED
            LED::State.StoredColor[i] = CRGB((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb); // store it
            sumR += LED::State.StoredColor[i].r; sumG += LED::State.StoredColor[i].g; sumB += LED::State.StoredColor[i].b; // accumulate for the average
        }
        const uint8_t avgR = sumR / ledlimit, avgG = sumG / ledlimit, avgB = sumB / ledlimit; // the average colour across all LEDs
        difColor = { avgR, avgG, avgB, avgR, avgG, avgB };               // stage the average as the diffuser's colour
        haveDifColor = true;                                             // mark as resolved
    }

    if (!haveDifColor) {                                                 // startMode 0 (or unhandled) - derive from existing state
        if (hbDual) {                                                    // HB is already in dual-colour mode
            const CRGB &cL = LED::State.StoredColor[LED::UCOM(0)];      // left context colour
            const CRGB &cR = LED::State.StoredColor[LED::UCOM(1)];      // right context colour
            difColor = { cL.r, cL.g, cL.b, cR.r, cR.g, cR.b };          // stage both halves for the diffuser
        } else {                                                         // single-colour HB - average the COM zone instead
            uint16_t sumR = 0, sumG = 0, sumB = 0;                       // running sums for the COM zone average
            for (int i = 0; i < LED_COM_NUM; i++) {                       // walk every COM LED
                const CRGB &c = LED::State.StoredColor[LED::COM(i)];    // this LED's stored colour
                sumR += c.r; sumG += c.g; sumB += c.b;                   // accumulate
            }
            const uint8_t avgR = sumR / LED_COM_NUM, avgG = sumG / LED_COM_NUM, avgB = sumB / LED_COM_NUM; // the COM zone's average colour
            difColor = { avgR, avgG, avgB, avgR, avgG, avgB };           // stage the average as the diffuser's colour
        }
        haveDifColor = true;                                             // mark as resolved
    }

    memcpy(LED::State.TargetColor, LED::State.StoredColor, ledlimit * sizeof(CRGB)); // seed every real LED's target from its stored colour

    for (int i = ledlimit; i < hbLimit; i++) {                           // walk every HB pixel
        int ref = LED_START_I_HB;                                       // default colour reference: the single stored HB colour
        if (startMode == 1 && i == LED_START_I_HB) {                    // fully-random mode also rolls HB's own base colour once
            const uint32_t rgb = LED::getRandomColor();                  // roll a random colour for HB
            LED::State.StoredColor[ref] = CRGB((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb); // store it
        }
        if (hbDual) {                                                    // HB dual-colour is configured
            ref = (i < (LED_START_I_HB + hbHalf)) ? LED::UCOM(0) : LED::UCOM(1); // left half uses UCOM(0), right half UCOM(1)
        }
        LED::State.TargetColor[i] = LED::State.StoredColor[ref];        // seed this HB pixel's target colour
    }

    MOTION::State.Status = motOFF;                                      // suspend motion detection while the TV is on
    APP::Am.Status     = false;                                         // clear ambient mode - TV on takes precedence
    APP::updStatus("TV::On");                                            // push the status change to the app

    HB::State.Phase   = 0; HB::State.ParamA   = 0;                      // reset HB's own scratch state
    TV::State.Transitioning = true;                                     // mark the on-sequence as now in flight

    SCHED::KillAllUnlocked();                                            // clear any stray unlocked tasks
    HB::EndTask();                                                       // stop any running HB idle effect

    DIF::AutoOn(EE_DIF_MODE_TV, haveDifColor ? &difColor : NULL);       // trigger the diffuser's TV-source auto-on with the resolved colour
    SCHED::TaskId newId = SCHED::AddTask("TV_On", "T_EFFECT_TV_ON", T_EFFECT_TV_ON, SCHED::Unit::MS,
                            LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), 1, false); // register the on-sequence master task
    SCHED::Scratch &S = SCHED::ScratchFor(newId);                        // the new task's scratch state
    S.phase = 0; S.paramA = 0; S.paramB = 0;                             // initialize it to start at phase 0 (fade-to-black)
}

const EffectHandler TV_ON_HANDLERS[] = {                             // TV-on sub-effect index -> handler function lookup table
    T_EFFECT_TV_ON_Default,                                           // 0: plain fade
    T_EFFECT_TV_ON_1_RandomStatic,                                    // 1: random order
    T_EFFECT_TV_ON_2_MidToOutSep,                                     // 2: centre outwards, zone by zone
    T_EFFECT_TV_ON_3_MidToOutAll,                                     // 3: centre outwards, all zones
    T_EFFECT_TV_ON_4_5_HalfRun,                                       // 4: two runners from the start of the ring
    T_EFFECT_TV_ON_4_5_HalfRun,                                       // 5: two runners from a random place
    T_EFFECT_TV_ON_6_7_MidToExt,                                      // 6: from top and bottom centre
    T_EFFECT_TV_ON_6_7_MidToExt,                                      // 7: from the middle of both sides
    T_EFFECT_TV_ON_8_ComEffect,                                       // 8: sweep in the COM zone
    T_EFFECT_TV_ON_9_QuadPointHB,                                     // 9: from the centre, waits for the HeartBeat strip
    T_EFFECT_TV_ON_10_LiquidFill,                                     // 10: fills up like a liquid
    T_EFFECT_TV_ON_11_PixelBoot                                       // 11: random pixels switch on
};
const int TV_ON_HANDLERS_COUNT = sizeof(TV_ON_HANDLERS) / sizeof(TV_ON_HANDLERS[0]); // number of entries in the TV-on handler table

const EffectHandler HB_ON_HANDLERS[] = {                             // TV-on HB helper index -> handler function lookup table
    T_EFFECT_H_FadeOn,                                                // 0: plain fade
    T_EFFECT_H_CenterBloom,                                           // 1: centre outwards
    T_EFFECT_H_LinearSweep,                                           // 2: left to right
    T_EFFECT_H_QuadPoint                                              // 3: from four points
};
const int HB_ON_HANDLERS_COUNT = sizeof(HB_ON_HANDLERS) / sizeof(HB_ON_HANDLERS[0]); // number of entries in the HB helper table

const EffectHandler TV_OFF_HANDLERS[] = {                            // TV-off sub-effect index -> handler function lookup table
    T_EFFECT_TV_OFF_Default,                                          // 0: plain fade
    T_EFFECT_TV_OFF_1_DelayWTvOff,                                    // 1: TV ring first, then random
    T_EFFECT_TV_OFF_2_DelayAll,                                       // 2: random order
    T_EFFECT_TV_OFF_3_SlowTvSequential,                               // 3: zone by zone
    T_EFFECT_TV_OFF_4_5_Countdown,                                    // 4: countdown along the TV ring
    T_EFFECT_TV_OFF_4_5_Countdown,                                    // 5: same countdown, flickering
    T_EFFECT_TV_OFF_6_RandomHalf,                                     // 6: two runners backwards
    T_EFFECT_TV_OFF_7_QuadPointHB                                     // 7: closes in on four points
};
const int TV_OFF_HANDLERS_COUNT = sizeof(TV_OFF_HANDLERS) / sizeof(TV_OFF_HANDLERS[0]); // number of entries in the TV-off handler table

/**
 * DIAG_HEALTH CAT_TV - logs this module's full state: wiring/config,
 * EE-backed settings, live detection state, and the on/off event log
 * ring buffer.
 *
 * @returns void — logs the TV diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "==== TV  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Pin [%d] ADC divider [%d]", TV_PIN, TV_ADC_DIVIDER); // report pin, ADC divider
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Debounce [%d] ms read every [%d] ms", TV_DEBOUNCE_TIME, TV_READ_STATUS_TIME); // report debounce, read every
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Log slots [%d]", TV_LOG_INDEX_MAX); // report log slots

    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "==== TV  settings ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "On effect [%d] off effect [%d] off delay [%d] s", // report on effect, off effect, off delay
        EE::Get(EE_TV_ON_EFF), EE::Get(EE_TV_OFF_EFF), EE::Get(EE_OTHER_TO_OFF_TIME));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Brightness TV:%d COM:%d UCOM:%d BED:%d LAMP:%d", // report brightness TV, COM, UCOM, BED, LAMP
        EE::Get(EE_TV_BR_TV), EE::Get(EE_TV_BR_COM), EE::Get(EE_TV_BR_UCOM), EE::Get(EE_TV_BR_BED), EE::Get(EE_TV_BR_LAMP));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "TV-on HB effect [%d] random colour start [%d]", // report TV-on HB effect, random colour start
        EE::Get(EE_TV_ON_HB_EFF), EE::Get(EE_TV_RANDOM_COLOR_START));

    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "==== TV  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Status [%s] last status [%s] transitioning [%s]", // report status, last status, transitioning
        TV::State.Status ? "ON" : "OFF", TV::State.LastStatus ? "ON" : "OFF", TV::State.Transitioning ? "yes" : "no");
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Pin value [%d] previous [%d]", TV::State.PinValue, TV::State.PrevPinValue); // report pin value, previous
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Last read [%lu] ms ago last debounce [%lu] ms ago", // report last read, last debounce
        TimeNow - TV::State.LastReadStatus, TimeNow - TV::State.LastDebounceTime);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "Countdown timer [%lu] ms remaining", (TV::State.CountdownTimer > TimeNow) ? (TV::State.CountdownTimer - TimeNow) : 0); // report countdown timer, remaining

    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "==== TV  event log ===="); // section header
    for (int i = 0; i < TV_LOG_INDEX_MAX; i++) {                      // every log entry
        if (TV::State.LOG[i].epoch == 0) continue;                    // never used, skip
        const uint32_t ep = TV::State.LOG[i].epoch;                   // its timestamp
        APP::termMsgLog(APP_LOG_INF, APP_SRC_TV, "TV", __func__, "[%s%d:%s%d:%s%d] [%s%d-%s%d-%d] -> %s pin [%d]->[%d]", // report one change: when, direction, pin readings
            TIMEVAL(hour(ep)), TIMEVAL(minute(ep)), TIMEVAL(second(ep)),
            TIMEVAL(day(ep)), TIMEVAL(month(ep)), year(ep),
            TV::State.LOG[i].Event ? "ON" : "OFF", TV::State.LOG[i].PinValueBefore, TV::State.LOG[i].PinValueAtTrigger);
    }
}

} // namespace TV
