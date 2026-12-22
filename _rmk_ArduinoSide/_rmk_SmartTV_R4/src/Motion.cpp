/**
 * File: Motion.cpp
 * Description: Motion-sensor subsystem for the SmartTV_R4 firmware.
 *              Debounces the COM/BED PIR pins, drives the motion-on lighting
 *              sequencer (six selectable sub-effects plus a shared master
 *              task), the off-fade sequencer, live colour-renewal while a
 *              zone stays lit, and the lux-adaptation nudge that re-targets
 *              the currently-lit zone's brightness when ambient light
 *              changes mid-cycle.
 * Author: FuzzBC
 * Date: 2026-08-27
 */

#include "Motion.h"                                                     // this module's own declarations
#include "Globals.h"                                                    // shared state structs, EE_* indices, pin defs
#include "Led.h"                                                        // LED zone mappers, TG_BRIGHTNESS/TG_COLOR steppers
#include "Lisens.h"                                                     // light sensor (LISENS::ResetTime)
#include "Eeprom.h"                                                     // EE::Get() persisted-setting accessor
#include "AppLink.h"                                                    // APP::updStatus/updDeltaColors/termMsgLog
#include "DifLink.h"                                                    // DIF::AutoOn/AutoOff diffuser triggers
#include "Udpraw.h"                                                     // (transitively required by Globals/Led usage below)
#include <math.h>                                                       // round() used in the collision effect's HB scale factor
#include <TimeLib.h>                                                    // hour()/minute()/second()/day()/month()/year() (Debug()'s trigger log)

namespace MOTION {                                                      // motion-sensor subsystem namespace

/**
 * Debounces MOTION_PIN_COM/MOTION_PIN_BED (TestMode-overridable), then on a
 * confirmed trigger either starts a fresh motion-on cycle or keeps an
 * already-lit cycle alive (renewing colour / arming the auto-off timer as
 * configured). Also clears motAUTOOFF back to motON once BED goes idle.
 *
 * @returns void — advances the motion state machine and may start/renew/end a lighting cycle as a side effect.
 */
void Status() {                                                          // debounces PIR pins, starts/renews/holds motion-on cycle
    if (MOTION::State.Status > motOFF) {                                // motion subsystem is enabled
        bool motionOn = false;                                           // true once a debounced trigger is confirmed

        int simulatedCom = 0;                                            // this tick's effective COM pin reading
        int simulatedBed = 0;                                            // this tick's effective BED pin reading

        if (TestMode == _testmode_motionCom) {                          // test mode forcing a COM trigger
            simulatedCom = 1;                                            // simulate COM active
        } else if (TestMode == _testmode_motionBed) {                   // test mode forcing a BED trigger
            simulatedBed = 1;                                            // simulate BED active
        } else {                                                         // normal operation
            simulatedCom = PinStatus(MOTION_PIN_COM);                   // read the real COM pin
            simulatedBed = PinStatus(MOTION_PIN_BED);                   // read the real BED pin
        }

        DLOGV_MOTION("com=[%d] bed=[%d] trigger=[%d] status=[%d]", simulatedCom, simulatedBed, (int)MOTION::State.Trigger, (int)MOTION::State.Status); // verbose per-tick trace

        if ((simulatedCom + simulatedBed) && !MOTION::State.Trigger) {  // a fresh pin activation with no trigger armed yet
            DLOG_MOTION("new trigger armed (com=[%d] bed=[%d])", simulatedCom, simulatedBed); // log the new trigger
            MOTION::State.Trigger = true;                                 // arm the debounce trigger
            MOTION::State.TriggerTime = TimeNow;                         // record when it armed
        } else {                                                         // no fresh activation this tick
            if (MOTION::State.Trigger && (simulatedCom + simulatedBed)) { // a trigger is armed and the pin is still active
                if (((TimeNow - MOTION::State.TriggerTime) > MOTION_TIME_FIX)) { // debounce window elapsed
                    MOTION::State.Trigger = false;                        // clear the trigger
                    motionOn = true;                                      // confirm the motion event
                }
            } else {                                                     // pin went inactive before debounce elapsed
                MOTION::State.Trigger = false;                            // clear the trigger, treat as noise
            }
        }

        if (motionOn && (TimeNow - MOTION::State.LastCheck > MOTION_CHECK_TIME)) { // confirmed motion, at most once per interval (rollover-safe)
            if (MOTION::State.Status > motON) {                         // a zone is already lit (motCOM/motBED/motAUTOOFF)
                if (!MOTION::State.AutoOffTime && simulatedBed) {       // BED still active and no auto-off timer armed yet
                    MOTION::State.AutoOffTime = (TimeNow + (uint32_t)EE::Get(EE_MOTION_AUTO_OFF_TIME) * 60000UL) | 1UL; // deadline, never exactly 0 because 0 means "not armed"
                } else if (MOTION::State.AutoOffTime && (int32_t)(TimeNow - MOTION::State.AutoOffTime) >= 0) { // deadline reached (rollover-safe)
                    DLOG_MOTION("auto-off timer elapsed - going motAUTOOFF");   // log the transition
                    MOTION::State.Status = motAUTOOFF;                    // mark the zone as auto-off pending
                    SCHED::KillAllUnlocked();                             // clear any stray unlocked tasks
                    SCHED::TaskId offId = SCHED::AddTask("MOTION_Status", "T_EFFECT_MOTION_OFF", T_EFFECT_MOTION_OFF, SCHED::Unit::MS,
                                              LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), 1, false); // arm the off-fade sequencer
                    SCHED::ScratchFor(offId).phase = 0;                  // start the off-fade at HB's phase
                    MOTION::State.Transitioning = true;                  // mark a transition in progress
                } else {                                                  // still within the auto-off window - keep the zone alive
                    SCHED::KillAllUnlocked();                             // clear any stray unlocked tasks
                    SCHED::TaskId offId = SCHED::AddTask("MOTION_Status", "T_EFFECT_MOTION_OFF", T_EFFECT_MOTION_OFF, SCHED::Unit::MS,
                                              LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), S_TO_MS(EE::Get(EE_MOTION_ON_TIME)), false); // re-arm the off-fade after the on-time window
                    SCHED::ScratchFor(offId).phase = 0;                  // start the off-fade at HB's phase
                    MOTION::State.Transitioning = false;                 // no transition in progress while just renewing the hold

                    // Colour-renewal (EE_MOTION_RANDOM_COLOR re-picking every
                    // EE_MOTION_RENEW_COLOR_TIME) is deliberately BED-only -
                    // simulatedCom never reaches this branch, by design, not
                    // an oversight. Don't "fix" this to also cover COM
                    // without checking that's actually still wanted.
                    if (simulatedBed) {                                   // only BED renews colour
                        if (EE::Get(EE_MOTION_RANDOM_COLOR) && (TimeNow - MOTION::State.LastChangeColor > S_TO_MS(EE::Get(EE_MOTION_RENEW_COLOR_TIME)))) { // time for new random colours (rollover-safe)
                            for (int i = 0; i < LED_NUM_TOTAL; i++) {     // walk every physical LED
                                if ((LED::State.CurrentColor[i].r + LED::State.CurrentColor[i].g + LED::State.CurrentColor[i].b) > 0) { // this LED is currently lit
                                    const uint32_t rgb = LED::getRandomColor(); // pick a fresh random colour
                                    LED::State.TargetColor[i].r = (uint8_t)(rgb >> 16); // unpack red channel
                                    LED::State.TargetColor[i].g = (uint8_t)(rgb >> 8); // unpack green channel
                                    LED::State.TargetColor[i].b = (uint8_t)rgb; // unpack blue channel
                                }
                            }
                            SCHED::AddTask("MOTION_Status", "T_MOTION_CHANGE_COLOR", T_MOTION_CHANGE_COLOR, SCHED::Unit::MS,
                                          LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), 1, false); // arm the smooth colour transition to the new targets
                            MOTION::State.LastChangeColor = TimeNow;      // record this renewal's timestamp

                            // Diffuser mirrors whichever HB pixel is
                            // actually lit right now, not an average across
                            // every lit LED (averaging many independently-
                            // random full-saturation hues regresses toward
                            // gray/white - that's what was washing the
                            // diffuser out to near-white on most renewals),
                            // and not a hardcoded HB(0) (HB(0) sits at the
                            // strip's fake/off end and is never actually
                            // lit, so a fixed index silently skipped the
                            // diffuser update on every renewal).
                            int hbLed = -1;                                // real LED index of the first lit HB pixel found, if any
                            for (int h = 0; h < LED_HB_NUM; h++) {         // walk the HB zone looking for a lit pixel
                                int p = LED::HB(h);                         // this HB-relative index's real LED index
                                if ((LED::State.TargetColor[p].r + LED::State.TargetColor[p].g + LED::State.TargetColor[p].b) > 0) { // this HB pixel is lit
                                    hbLed = p;                               // use it
                                    break;                                   // first lit HB pixel is enough
                                }
                            }

                            if (hbLed >= 0) {                               // found a lit HB pixel
                                const CRGB &hb = LED::State.TargetColor[hbLed]; // its freshly-picked colour
                                DIF_Colorx motionColor = { hb.r, hb.g, hb.b, hb.r, hb.g, hb.b }; // build the diffuser colour payload
                                DIF::AutoOn(EE_DIF_MODE_MOTION, &motionColor); // push the renewed colour to the diffuser
                            }
                        }
                    } else {                                              // COM-only trigger - no auto-off timer applies
                        MOTION::State.AutoOffTime = 0;                    // ensure the auto-off deadline stays cleared
                    }

                    MOTION::State.LOG[0].epoch = RTC_TimeClient.getEpochTime(); // refresh the most recent log entry's timestamp
                }
            } else {                                                     // no zone lit yet - start a fresh motion-on cycle
                MOTION::State.Status = (simulatedCom ? motCOM : motBED); // record which sensor triggered
                APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", "Status", "ON via [%s]", simulatedCom ? "COM" : "BED"); // log the trigger source
                PROFILE::Arm(PROFILE::REASON_MOTION);                    // arm the loop-phase profiler for this event

                MOTION::State.LastChangeColor = TimeNow;                 // seed the colour-renewal timestamp
                LED::shuffleArray(LED::State.PixelOrder, LED_NUM - LED_HB_NUM_FAKE); // reshuffle the pixel order for effect 3's random reveal

                MOTION::State.Transitioning = true;                      // mark a transition in progress
                SCHED::KillAllUnlocked();                                 // clear any stray unlocked tasks
                SCHED::TaskId onId = SCHED::AddTask("MOTION_Status", "T_EFFECT_MOTION_ON", T_EFFECT_MOTION_ON, SCHED::Unit::MS,
                                          LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), 1, false); // arm the motion-on master task
                SCHED::Scratch &S0 = SCHED::ScratchFor(onId);            // that task's private scratch state
                S0.phase = 0; S0.paramA = 0; S0.paramB = 0;              // start it at phase 0 (fade-to-black)

                if (EE::Get(EE_MOTION_RANDOM_COLOR)) {                  // random-colour mode
                    const uint32_t rgb = LED::getRandomColor();          // pick a fresh random colour
                    const uint8_t r = (uint8_t)(rgb >> 16), g = (uint8_t)(rgb >> 8), b = (uint8_t)rgb; // unpack channels
                    DIF_Colorx motionColor = { r, g, b, r, g, b };       // build the diffuser colour payload
                    DIF::AutoOn(EE_DIF_MODE_MOTION, &motionColor);       // push it to the diffuser
                } else {                                                  // fixed motion colour
                    DIF_Colorx motionColor = { MOTION::State.Color.r, MOTION::State.Color.g, MOTION::State.Color.b, // motion colour for both halves
                                                MOTION::State.Color.r, MOTION::State.Color.g, MOTION::State.Color.b }; // build the diffuser colour payload from the fixed colour
                    DIF::AutoOn(EE_DIF_MODE_MOTION, &motionColor);       // push it to the diffuser
                }

                MOTION::State.AutoOffTime = 0;                            // clear any stale auto-off deadline
                for (int i = MOTION_LOG_INDEX_MAX - 1; i > 0; i--) {     // walk the log ring backward
                    MOTION::State.LOG[i] = MOTION::State.LOG[i - 1];     // shift each entry down to make room at [0]
                }
                MOTION::State.LOG[0].epoch = RTC_TimeClient.getEpochTime(); // record this trigger's timestamp
                MOTION::State.LOG[0].TriggerBy = MOTION::State.Status;  // record which sensor triggered it
            }

            APP::updStatus("MOTION::Status");                           // push the status change to the app
            MOTION::State.LastCheck = TimeNow;                           // record when this check ran
        }
    } else if (MOTION::State.Status == motAUTOOFF && (TestMode == _testmode_motionBed ? false : !PinStatus(MOTION_PIN_BED))) { // auto-off pending and BED has gone idle (test mode never clears it this way)
        MOTION::State.AutoOffTime = 0;                                   // clear the auto-off deadline
        MOTION::State.Status = motON;                                    // restore the idle armed state
        APP::updStatus("MOTION::Status");                                // push the status change to the app
    }
}

/**
 * Thin wrapper so MOTION_ON_HANDLERS[0] shares the same void(TaskId)
 * signature as every other slot, even though the default effect itself
 * (unlike every other on-effect) reports completion via a bool return
 * rather than writing its own Scratch.phase.
 *
 * @param taskId Scheduler task id, forwarded to Scratch on completion.
 * @returns void — marks the task done once the wrapped effect reports completion.
 */
void T_EFFECT_MOTION_ON_Default_Wrapper(SCHED::TaskId taskId) {    // wraps bool-returning default effect into task signature
    if (!T_EFFECT_MOTION_ON_Default()) {                                // the default effect reports it has finished
        SCHED::ScratchFor(taskId).phase = SCHED::TASK_DONE;             // mark this task complete
    }
}

/**
 * Motion-on master task. Phase 0: fades everything to black, then fills
 * LED::State.TargetColor[] (static MOTION::State.Color or fresh random per
 * EE_MOTION_RANDOM_COLOR). Phases 1+: dispatches the configured sub-effect
 * each tick. On completion, chains T_EFFECT_MOTION_OFF after
 * EE_MOTION_ON_TIME.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — drives the motion-on lighting sequence as a side effect.
 */
void T_EFFECT_MOTION_ON(SCHED::TaskId taskId) {                    // motion-on master task, fades in then dispatches sub-effect
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                     // this task's private scratch state

    if (S.phase == 0) {                                                // fade-to-black-then-fill-targets phase
        bool fading = false;                                            // true if any LED is still fading toward black
        const int fadeInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused

        for (int i = 0; i < LED_NUM_TOTAL; i++) {                       // walk every physical LED
            if (LED::TG_BRIGHTNESS(i, 0, fadeInc, false)) {             // step brightness toward black
                LED::setPixel(i, LED::State.TargetColor[i].r, LED::State.TargetColor[i].g, LED::State.TargetColor[i].b, 0, false); // repaint at the stepped (near-zero) brightness
                fading = true;                                           // still fading
            }
        }

        if (!fading) {                                                  // every LED has reached black
            const bool useRandom = EE::Get(EE_MOTION_RANDOM_COLOR);    // whether to pick fresh random target colours

            for (int i = 0; i < LED_NUM_TOTAL; i++) {                   // walk every physical LED
                if (useRandom) {                                         // random-colour mode
                    const uint32_t rgb = LED::getRandomColor();          // pick a fresh random colour
                    LED::State.TargetColor[i].r = (uint8_t)(rgb >> 16); // unpack red channel
                    LED::State.TargetColor[i].g = (uint8_t)(rgb >> 8);  // unpack green channel
                    LED::State.TargetColor[i].b = (uint8_t)rgb;         // unpack blue channel
                } else {                                                  // fixed motion colour
                    LED::State.TargetColor[i].r = MOTION::State.Color.r; // apply the fixed colour's red channel
                    LED::State.TargetColor[i].g = MOTION::State.Color.g; // apply the fixed colour's green channel
                    LED::State.TargetColor[i].b = MOTION::State.Color.b; // apply the fixed colour's blue channel
                }
            }
            APP::updDeltaColors();                                       // push the freshly-filled target colours to the app
        }

        if (!fading) {                                                  // targets are filled - advance to the sub-effect phase
            S.phase = 1; S.paramA = 0; S.paramB = 0;                    // start the configured sub-effect from scratch
        }
    }
    else if (S.phase != SCHED::TASK_DONE) {                            // sub-effect is running
        int effect = EE::Get(EE_MOTION_ON_EFF);                        // the configured on-effect index

        int motionEffIdx = effect;                                      // sanitised handler index
        if (motionEffIdx < 0 || motionEffIdx >= MOTION_ON_HANDLERS_COUNT) motionEffIdx = 0; // clamp an out-of-range setting to the default effect
        MOTION_ON_HANDLERS[motionEffIdx](taskId);                       // dispatch this tick to the configured sub-effect
    }

    MOTION::State.LastCheck = TimeNow;                                  // record this tick's timestamp
    LED::Show();                                                        // flag a pending refresh
    LISENS::ResetTime();                                                // reset the light sensor's sample timer

    if (S.phase == SCHED::TASK_DONE) {                                 // the sub-effect has finished
        DLOG_MOTION("on-effect [%d] complete, arming auto-off in [%d] s", EE::Get(EE_MOTION_ON_EFF), EE::Get(EE_MOTION_ON_TIME)); // log completion
        APP::updColors_Force();                                         // push a full colour sync
        S.phase = 0; S.paramA = 0; S.paramB = 0;                       // reset scratch state for the next cycle
        MOTION::State.Transitioning = false;                            // clear the transition flag
        SCHED::KillAllUnlocked();                                       // clear any stray unlocked tasks
        SCHED::TaskId offId = SCHED::AddTask("T_EFFECT_MOTION_ON", "T_EFFECT_MOTION_OFF", T_EFFECT_MOTION_OFF, SCHED::Unit::MS,
                                  LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS), S_TO_MS(EE::Get(EE_MOTION_ON_TIME)), false); // arm the off-fade after the configured on-time
        SCHED::ScratchFor(offId).phase = 0;                             // start the off-fade at HB's phase
    }
}

/**
 * Default motion-on sub-effect: center-out brightness bloom across BED
 * (+COM unless bed-only) and HB, with optional 15%-per-step divide-
 * brightness falloff. BED/COM bloom symmetrically; HB pivots on its real
 * physical center (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM), not the strip's
 * midpoint index, since its two arms aren't the same length.
 *
 * @returns true while any pixel is still fading toward its target, false once the bloom is complete.
 */
bool T_EFFECT_MOTION_ON_Default() {                                // center-out brightness bloom across zones (HB off-center pivot)
    bool active = false;                                                // true if any pixel is still stepping this tick

    const bool useDivide = EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS);       // whether the falloff-by-distance shaping is enabled
    const int baseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // lux-compensated target brightness
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused

    const int divLim = (MOTION::State.Status == motBED) ? (LED_BED_NUM >> 1) : (LED_COM_NUM >> 1); // falloff distance cap, scaled by which zone is master

    for (int z = 0; z < 3; z++) {                                       // walk BED(0)/COM(1)/HB(2) zones
        if (z == 1 && MOTION::State.Status == motBED) continue;        // skip COM entirely in bed-only mode

        int totalNum = LED::MotionZoneCount(z);                        // this zone's pixel count
        const bool isHB = (z == 2);                                     // HB's center isn't at totalNum/2 - BED/COM still are
        int halfL = isHB ? LED_HB_LEFT_NUM  : (totalNum >> 1);          // this zone's left-arm pixel count from center
        int halfR = isHB ? LED_HB_RIGHT_NUM : (totalNum >> 1);          // this zone's right-arm pixel count from center
        int steps = (halfL > halfR) ? halfL : halfR;                    // walk far enough to cover whichever arm is longer

        for (int i = 0; i < steps; i++) {                               // walk outward from the center

            int br = baseBr;                                             // this step's target brightness, before falloff
            if (useDivide) {                                             // falloff shaping enabled
                int step = (i > divLim) ? divLim : i;                    // clamp the step used for the falloff calc
                br = baseBr - ((baseBr * (step * 15)) / 100);           // reduce by 15% per step, capped at divLim
                if (br < 0) br = 0;                                      // clamp to zero
            }

            if (i < halfL) {                                             // left arm still has a pixel at this step
                int L = LED::MotionZonePixel(z, halfL - 1 - i);          // left-side pixel at this step
                if (LED::TG_BRIGHTNESS_ToTargetColor(L, br, brInc, false)) { // step the left pixel toward its target
                    active = true;                                            // still stepping
                }
            }

            if (i < halfR) {                                             // right arm still has a pixel at this step
                int R = LED::MotionZonePixel(z, halfL + i);              // right-side pixel at this step
                if (LED::TG_BRIGHTNESS_ToTargetColor(R, br, brInc, false)) { // step the right pixel toward its target
                    active = true;                                            // still stepping
                }
            }
        }
    }

    return active;                                                      // report whether any pixel is still moving
}

/**
 * Motion-on effect 1: BED (and COM unless bed-only) expand center-out one
 * step at a time, HB mapped proportionally to whichever zone is master;
 * optional 15%-per-step divide-brightness falloff. HB's left/right arms
 * pivot on its real physical center (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM) and
 * stop independently once their own (unequal) arm length is covered.
 *
 * @param tID This task's own scheduler id.
 * @returns void — advances the center-out expansion by one step as a side effect.
 */
void T_EFFECT_MOTION_ON_1_FromMiddle(SCHED::TaskId tID) {          // zones expand center-out one step at a time
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                        // this task's private scratch state
    bool N = false;                                                     // true if any pixel changed this tick
    bool Done = true;                                                   // true unless any zone still has steps remaining
    const int step = S.paramA;                                          // current expansion step index

    const int baseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // lux-compensated target brightness
    const int brInc  = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused

    int br = baseBr;                                                    // this step's target brightness, before falloff
    if (EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS)) {                        // falloff shaping enabled
        int reduction = (baseBr * (step * 15)) / 100;                  // 15% reduction per step
        br = baseBr - reduction;                                        // apply the reduction
        if (br < 0) br = 0;                                             // clamp to zero
    }

    const int halfBED = LED_BED_NUM >> 1;                               // BED zone midpoint
    if (step < halfBED) {                                               // BED still has steps remaining
        int idxL = LED::BED(halfBED - 1 - step);                        // left BED pixel at this step
        int idxR = LED::BED(halfBED + step);                            // right BED pixel at this step
        int pixels[2] = {idxL, idxR};                                   // both pixels to update this step
        for (int i = 0; i < 2; i++) {                                   // walk both pixels
            if (LED::TG_BRIGHTNESS_ToTargetColor(pixels[i], br, brInc, false)) { // step this pixel toward its target
                N = true;                                                 // changed this tick
            }
        }
        Done = false;                                                    // BED isn't finished yet
    }

    const int hbHalfL = LED_HB_LEFT_NUM;                                // HB left-arm pixel count from its real center
    const int hbHalfR = LED_HB_RIGHT_NUM;                               // HB right-arm pixel count from its real center
    const int hbSteps = (hbHalfL > hbHalfR) ? hbHalfL : hbHalfR;        // walk far enough to cover whichever HB arm is longer
    const int halfCOM = LED_COM_NUM >> 1;                               // COM zone midpoint
    const bool isBedOnly = (MOTION::State.Status == motBED);           // whether COM is excluded this cycle

    int limit = isBedOnly ? halfBED : halfCOM;                          // step count that drives HB's progress
    // Scaled to reach hbSteps (the LONGER HB arm) by the final master step -
    // not LED_HB_NUM/masterZoneCount, which was only ever calibrated to
    // reach LED_HB_NUM/2 (the old symmetric halfHB). With unequal arms,
    // that old ratio would strand the longer arm's last few pixels
    // permanently unlit.
    float hbRatio = (float)hbSteps / (float)limit;                     // HB-per-master-step ratio, scaled to the longer arm

    if (!isBedOnly && step < halfCOM) {                                 // COM still has steps remaining (only when not bed-only)
        int cIdxL = LED::COM(halfCOM - 1 - step);                       // left COM pixel at this step
        int cIdxR = LED::COM(halfCOM + step);                           // right COM pixel at this step
        int cPixels[2] = {cIdxL, cIdxR};                                // both pixels to update this step
        for (int i = 0; i < 2; i++) {                                   // walk both pixels
            if (LED::TG_BRIGHTNESS_ToTargetColor(cPixels[i], br, brInc, false)) { // step this pixel toward its target
                N = true;                                                 // changed this tick
            }
        }
        Done = false;                                                    // COM isn't finished yet
    }

    if (step < limit) {                                                 // HB still has steps remaining, driven by the master zone
        int hbStart = (int)(step * hbRatio);                            // first HB index covered by this master step
        int hbEnd   = (int)((step + 1) * hbRatio);                      // last HB index covered by this master step

        for (int h = hbStart; h < hbEnd && h < hbSteps; h++) {          // walk this step's HB slice, out to the longer arm
            if (h < hbHalfL) {                                           // left arm still has a pixel at this offset
                int hIdxL = LED::HB(hbHalfL - 1 - h);                    // left HB pixel at this offset
                if (LED::TG_BRIGHTNESS_ToTargetColor(hIdxL, br, brInc, false)) { // step this pixel toward its target
                    N = true;                                             // changed this tick
                }
            }
            if (h < hbHalfR) {                                           // right arm still has a pixel at this offset
                int hIdxR = LED::HB(hbHalfL + h);                        // right HB pixel at this offset
                if (LED::TG_BRIGHTNESS_ToTargetColor(hIdxR, br, brInc, false)) { // step this pixel toward its target
                    N = true;                                             // changed this tick
                }
            }
        }
        Done = false;                                                    // HB isn't finished yet
    }

    if (!N) {                                                           // nothing changed this tick - either fully done or ready to advance
        if (Done) {                                                     // every zone has finished expanding
            S.phase = SCHED::TASK_DONE;                                 // mark this task complete
        } else {                                                        // still expanding, just settled at this step
            APP::updDeltaColors();                                       // push the settled colours to the app
            S.paramA++;                                                  // advance to the next expansion step
        }
    }
}

/**
 * Motion-on effect 2: scans BED(+COM) left-to-right at 15% (or full when
 * dividing), then right-to-left at full, then a final bloom to 100%; HB
 * tracks the master scan proportionally. Divide-brightness mode skips the
 * second pass.
 *
 * @param tID This task's own scheduler id.
 * @returns void — advances the scan/bloom sequence by one step as a side effect.
 */
void T_EFFECT_MOTION_ON_2_LineMoving(SCHED::TaskId tID) {          // zones scan left-to-right then right-to-left then bloom
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                        // this task's private scratch state
    const int phase = S.phase;                                          // current sub-phase
    const int ta = S.paramA;                                            // current scan index within the phase

    const int baseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // lux-compensated target brightness
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused
    const bool isBedOnly = (MOTION::State.Status == motBED);           // whether COM is excluded this cycle
    const bool useDiv = EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS);          // whether falloff shaping is enabled (skips the second scan pass)

    if (phase == 1) {                                                  // entry phase - initialize the scan
        S.paramA = 0;                                                   // reset the scan index
        S.phase++;                                                      // advance to the left-to-right scan phase
    }
    else if (phase == 2 || phase == 3) {                               // left-to-right (2) or right-to-left (3) scan
        int masterNum = isBedOnly ? LED_BED_NUM : (LED_BED_NUM + LED_COM_NUM); // total pixels in the master scan
        float hbRatio = (float)LED_HB_NUM / (float)masterNum;          // HB-per-master-pixel ratio

        if (ta < masterNum) {                                           // scan still in progress
            int scanIdx = (phase == 2) ? ta : (masterNum - 1 - ta);    // direction-adjusted scan index
            int currentPixel;                                           // resolved real LED index for this scan position
            if (isBedOnly) {                                            // BED-only master zone
                currentPixel = LED::BED(scanIdx);                       // resolve within BED
            } else {                                                    // BED+COM master zone
                if (scanIdx < LED_BED_NUM) {                            // this position falls within BED
                    currentPixel = LED::BED(scanIdx);                   // resolve within BED
                } else {                                                 // this position falls within COM
                    currentPixel = LED::COM(scanIdx - LED_BED_NUM);     // resolve within COM
                }
            }

            int target;                                                 // this scan position's target brightness
            if (useDiv) {                                               // falloff shaping enabled
                int dist = abs(scanIdx - (masterNum >> 1));             // distance from the master zone's center
                int reduction = (baseBr * (dist * 15)) / 100;          // 15% reduction per unit distance
                target = baseBr - reduction;                            // apply the reduction
                if (target < 0) target = 0;                             // clamp to zero
            } else {                                                    // no falloff - flat scan levels
                target = (phase == 2) ? (baseBr * 15 / 100) : baseBr;  // first pass dim (15%), second pass full
            }

            LED::State.CurrentBrightness[currentPixel] = target;       // set this pixel's brightness directly (no stepping - instant scan)

            int hbStart = (int)(scanIdx * hbRatio);                    // first HB index covered by this scan position
            int hbEnd   = (int)((scanIdx + 1) * hbRatio) + 3;          // last HB index covered, padded by 3 to avoid gaps from rounding
            for (int h = hbStart; h < hbEnd && h < LED_HB_NUM; h++) {  // walk this position's HB slice
                int p = LED::HB(h);                                     // resolve this HB pixel's real index
                LED::State.CurrentBrightness[p] = target;               // set its brightness directly, matching the master scan
            }

            for (int i = 0; i < LED_NUM_TOTAL; i++) {                   // walk every physical LED
                LED::setPixel(i, LED::State.TargetColor[i].r, LED::State.TargetColor[i].g, LED::State.TargetColor[i].b, LED::State.CurrentBrightness[i], false); // repaint at its (possibly just-updated) brightness
            }
            LED::Show();                                                 // flag a pending refresh
            S.paramA++;                                                  // advance the scan index
        } else {                                                        // this scan pass has covered every pixel
            if (useDiv && phase == 2) {                                 // falloff mode skips the right-to-left pass entirely
                S.phase = SCHED::TASK_DONE;                             // mark this task complete
                S.paramA = 0;                                            // reset scratch (defensive, task is done)
            } else {                                                    // advance to the next pass
                S.phase++;                                               // move to the next scan phase (or bloom phase)
                S.paramA = 0;                                            // reset the scan index for the new phase
            }
        }
    }
    else if (phase == 4) {                                             // final bloom-to-100% phase
        bool N = false;                                                  // true if any pixel is still fading this tick
        for (int z = 0; z < 3; z++) {                                   // walk BED(0)/COM(1)/HB(2) zones
            if (z == 1 && isBedOnly) continue;                          // skip COM entirely in bed-only mode
            int num = LED::MotionZoneCount(z);                          // this zone's pixel count
            for (int i = 0; i < num; i++) {                              // walk every pixel in this zone
                int p = LED::MotionZonePixel(z, i);                      // resolve this zone-relative index to a real LED index
                if (LED::TG_BRIGHTNESS_ToTargetColor(p, baseBr, brInc, false)) { // step this pixel toward full brightness
                    N = true;                                             // still fading
                }
            }
        }
        if (!N) {                                                       // bloom has settled
            S.phase = SCHED::TASK_DONE;                                 // mark this task complete
            APP::updDeltaColors();                                       // push the final colours to the app
        } else {                                                        // still fading
            LED::Show();                                                 // flag a pending refresh
            APP::updDeltaColors();                                       // push the in-progress colours to the app
        }
    }
    else {                                                              // any unexpected phase value
        S.phase = SCHED::TASK_DONE;                                     // fail safe - mark this task complete
    }
}

/**
 * Motion-on effect 3: random-order LED-by-LED fade-in via
 * LED::State.PixelOrder[], skipping LEDs outside BED/COM, with a
 * proportional HB block per LED and optional divide-brightness falloff by
 * distance from zone center.
 *
 * @param tID This task's own scheduler id.
 * @returns void — advances the random-order fade-in by one LED as a side effect.
 */
void T_EFFECT_MOTION_ON_3_Random(SCHED::TaskId tID) {              // random-order LED-by-LED fade-in via pixel order
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                        // this task's private scratch state

    if (S.phase == 1) {                                                // scanning for the next eligible LED
        if (S.paramA < LED_NUM - LED_HB_NUM_FAKE) {                    // still within the shuffled pixel order
            int led = LED::State.PixelOrder[S.paramA];                 // this position's LED index (shuffled order)
            bool Find = false;                                          // whether this LED belongs to BED or COM
            int activeIdx = -1;                                        // this LED's zone-relative index once found

            for (int i = 0; i < LED_BED_NUM; i++) {                     // search BED for this LED
                if (led == LED::BED(i)) {                                // found it in BED
                    Find = true; activeIdx = i; break;                  // record the match and stop searching
                }
            }

            if (!Find && MOTION::State.Status != motBED) {             // not found in BED and COM is eligible this cycle
                for (int i = 0; i < LED_COM_NUM; i++) {                  // search COM for this LED
                    if (led == LED::COM(i)) {                            // found it in COM
                        Find = true;                                     // record the match
                        activeIdx = LED_BED_NUM + i;                    // COM indices continue after BED's range
                        break;                                           // stop searching
                    }
                }
            }

            if (Find) {                                                 // this LED belongs to BED or COM
                S.paramB = activeIdx;                                    // remember its zone-relative index for phase 2
                SCHED::SetInterval(tID, SCHED::Unit::MS, LED::getLuxAdaptDelay(SMOOTH_CHANGE_TICK_MS)); // slow down to the fade cadence
                S.phase = 2;                                             // advance to the fade-in phase
            } else {                                                    // this LED isn't in BED/COM (e.g. TV/LAMP/UCOM) - skip it
                SCHED::SetInterval(tID, SCHED::Unit::MS, 1);            // re-run almost immediately to keep scanning
                S.paramA++;                                              // advance to the next pixel-order position
            }
        } else {                                                        // every pixel-order position has been scanned
            S.phase = SCHED::TASK_DONE;                                 // mark this task complete
        }
        return;                                                         // done for this tick
    }
    else if (S.phase == 2) {                                           // fading in the currently-selected LED
        int mainLed = LED::State.PixelOrder[S.paramA];                 // this position's LED index
        int activeIdx = S.paramB;                                       // its remembered zone-relative index

        const int baseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // lux-compensated target brightness
        const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused

        int targetBr = baseBr;                                          // this LED's target brightness, before falloff
        if (EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS)) {                    // falloff shaping enabled
            int dist = 0;                                                // distance from this LED's zone center
            if (activeIdx < LED_BED_NUM) {                               // this LED is in BED
                dist = abs(activeIdx - (LED_BED_NUM >> 1));             // distance from BED's center
            } else {                                                     // this LED is in COM
                int comLocalIdx = activeIdx - LED_BED_NUM;               // COM-relative index
                dist = abs(comLocalIdx - (LED_COM_NUM >> 1));           // distance from COM's center
            }
            int reduction = (baseBr * (dist * 15)) / 100;              // 15% reduction per unit distance
            targetBr = baseBr - reduction;                              // apply the reduction
            if (targetBr < 0) targetBr = 0;                             // clamp to zero
        }

        bool stillFading = false;                                       // true if this LED or its HB block is still stepping

        if (LED::TG_BRIGHTNESS_ToTargetColor(mainLed, targetBr, brInc, false)) { // step the selected LED toward its target
            stillFading = true;                                          // still fading
        }

        int totalActiveMain = (MOTION::State.Status == motBED) ? LED_BED_NUM : (LED_BED_NUM + LED_COM_NUM); // total pixels in whichever zone(s) are active
        float ratio = (float)LED_HB_NUM / (float)totalActiveMain;      // HB-per-main-LED ratio
        int hbStart = (int)(activeIdx * ratio);                        // first HB index covered by this LED
        int hbEnd   = (int)((activeIdx + 1) * ratio);                  // last HB index covered by this LED

        for (int h = hbStart; h < hbEnd && h < LED_HB_NUM; h++) {      // walk this LED's HB slice
            int hbLed = LED::HB(h);                                     // resolve this HB pixel's real index
            if (LED::TG_BRIGHTNESS_ToTargetColor(hbLed, targetBr, brInc, false)) { // step this HB pixel toward the same target
                stillFading = true;                                      // still fading
            }
        }

        if (!stillFading) {                                             // this LED and its HB block have settled
            SCHED::SetInterval(tID, SCHED::Unit::MS, 1);                // resume scanning at fast cadence
            S.paramA++;                                                  // advance to the next pixel-order position
            S.phase = 1;                                                 // go back to scanning for the next eligible LED
            APP::updDeltaColors();                                       // push the settled colours to the app
        }
        return;                                                         // done for this tick
    }
}

/**
 * Motion-on effect 4: HB fast inward scan (double speed) followed by
 * BED(+COM) bloom outward from center, with optional 15%-per-step
 * divide-brightness falloff. The HB scan pivots on its real physical
 * center (LED_HB_LEFT_NUM/LED_HB_RIGHT_NUM) and each arm stops
 * independently once its own (unequal) length is covered.
 *
 * @param tID This task's own scheduler id.
 * @returns void — advances the HB scan / zone bloom sequence by one step as a side effect.
 */
void T_EFFECT_MOTION_ON_4_Cascade(SCHED::TaskId tID) {             // HB fast inward scan then zone bloom outward
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                        // this task's private scratch state
    const int phase = S.phase;                                          // current sub-phase
    const int ta = S.paramA;                                            // current step index within the phase

    const int baseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // lux-compensated target brightness
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused
    const bool isBedOnly = (MOTION::State.Status == motBED);           // whether COM is excluded this cycle
    const bool useDiv = EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS);          // whether falloff shaping is enabled

    if (phase == 1) {                                                  // entry phase - initialize the HB scan
        S.paramA = 0;                                                   // reset the step index
        S.phase++;                                                      // advance to the HB scan phase
    }
    else if (phase == 2) {                                             // HB inward scan (double speed)
        const int hbHalfL = LED_HB_LEFT_NUM;                            // HB left-arm pixel count from its real center
        const int hbHalfR = LED_HB_RIGHT_NUM;                           // HB right-arm pixel count from its real center
        const int hbSteps = (hbHalfL > hbHalfR) ? hbHalfL : hbHalfR;    // scan far enough to cover whichever arm is longer

        int headIdx = ta * 2;                                           // double-speed scan head position
        bool stillMapping = false;                                      // true if this scan step changed any pixel

        for (int i = 0; i <= headIdx && i < hbSteps; i++) {             // walk every position the head has already passed
            if (i < hbHalfL) {                                           // left arm still has a pixel at this offset
                int L = LED::HB(hbHalfL - 1 - i);                        // left HB pixel at this offset
                if (LED::TG_BRIGHTNESS_ToTargetColor(L, baseBr, brInc, false)) { // step this pixel toward full brightness
                    stillMapping = true;                                  // still stepping
                }
            }
            if (i < hbHalfR) {                                           // right arm still has a pixel at this offset
                int R = LED::HB(hbHalfL + i);                            // right HB pixel at this offset
                if (LED::TG_BRIGHTNESS_ToTargetColor(R, baseBr, brInc, false)) { // step this pixel toward full brightness
                    stillMapping = true;                                  // still stepping
                }
            }
        }

        if (!stillMapping && headIdx >= hbSteps) {                     // HB scan has fully swept and settled
            S.phase++;                                                  // advance to the zone-bloom phase
            S.paramA = 0;                                                // reset the step index for the new phase

            APP::updDeltaColors();                                       // push the settled HB colours to the app
        } else {                                                        // still scanning
            S.paramA++;                                                  // advance the scan head
            LED::Show();                                                 // flag a pending refresh
        }
    }
    else if (phase == 3) {                                             // BED(+COM) bloom outward from center
        bool N = false;                                                  // true if any pixel changed this tick
        int floorLimit = isBedOnly ? (LED_BED_NUM >> 1) : (LED_COM_NUM >> 1); // step count needed to fully cover the master zone

        for (int z = 0; z < 2; z++) {                                   // walk BED(0)/COM(1) zones
            if (z == 1 && isBedOnly) continue;                          // skip COM entirely in bed-only mode

            int num = LED::MotionZoneCount(z);                          // this zone's pixel count
            int mid = num >> 1;                                          // this zone's midpoint

            for (int i = 0; i <= ta && i < mid; i++) {                  // walk outward up to the current step
                int L = LED::MotionZonePixel(z, mid - 1 - i);           // left-side pixel at this step
                int R = LED::MotionZonePixel(z, mid + i);                // right-side pixel at this step

                int target = baseBr;                                     // this step's target brightness, before falloff
                if (useDiv) {                                            // falloff shaping enabled
                    int reduction = (baseBr * (i * 15)) / 100;          // 15% reduction per step
                    target = baseBr - reduction;                         // apply the reduction
                    if (target < 0) target = 0;                          // clamp to zero
                }

                int pix[2] = {L, R};                                     // both pixels to update at this step
                for (int s = 0; s < 2; s++) {                            // walk both pixels
                    if (LED::TG_BRIGHTNESS_ToTargetColor(pix[s], target, brInc, false)) { // step this pixel toward its target
                        N = true;                                         // changed this tick
                    }
                }
            }
        }

        if (!N && ta >= floorLimit) {                                   // nothing changed and every step has been covered
            S.phase = SCHED::TASK_DONE;                                 // mark this task complete
        } else {                                                        // still blooming
            if (ta < floorLimit) S.paramA++;                            // advance to the next step, if not yet at the floor
            LED::Show();                                                 // flag a pending refresh
            APP::updDeltaColors();                                       // push the in-progress colours to the app
        }
    }
    else {                                                              // any unexpected phase value
        S.phase = SCHED::TASK_DONE;                                     // fail safe - mark this task complete
    }
}

/**
 * Motion-on effect 5: BED/COM/HB edges zip inward to center (optional
 * 15%-per-effective-step falloff, HB distance normalised by
 * LED_HB_NUM/LED_COM_NUM so its gradient slope matches the other zones),
 * then all pixels bloom to their final target. HB's center pivot is its
 * real physical center (LED_HB_LEFT_NUM), not num/2 - its two edges are
 * different distances away and each zips in on its own arm length. A
 * tick-count safety cap (MOTION_COLLISION_BLOOM_MAX_TICKS) snaps any pixel
 * that fails to converge straight to target instead of stepping it — see
 * the inline comment for the production incident this fixes.
 *
 * @param tID This task's own scheduler id.
 * @returns void — advances the collision/bloom sequence by one step as a side effect.
 */
void T_EFFECT_MOTION_ON_5_TheCollision(SCHED::TaskId tID) {        // zone edges zip inward to center then bloom
    SCHED::Scratch &S = SCHED::ScratchFor(tID);                        // this task's private scratch state
    const int phase = S.phase;                                          // current sub-phase
    const int ta = S.paramA;                                            // current step index within the phase

    const int baseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // lux-compensated target brightness
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused
    const bool isBedOnly = (MOTION::State.Status == motBED);           // whether COM is excluded this cycle
    const bool useDiv = EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS);          // whether falloff shaping is enabled

    const int hbScale = (LED_COM_NUM > 0) ? (int)round((float)LED_HB_NUM / LED_COM_NUM) : 1; // HB distance normaliser so its gradient matches BED/COM

    if (phase == 1) {                                                  // entry phase - initialize the zip-in
        S.paramA = 0; S.phase++;                                        // reset the step index and advance to the zip-in phase
    }
    else if (phase == 2) {                                             // edges zip inward to center
        bool stillMoving = false;                                        // true if any zone still has steps remaining

        for (int z = 0; z < 3; z++) {                                   // walk BED(0)/COM(1)/HB(2) zones
            if (z == 1 && isBedOnly) continue;                          // skip COM entirely in bed-only mode

            int num = LED::MotionZoneCount(z);                          // this zone's pixel count
            const bool isHB = (z == 2);                                  // HB's center isn't at num/2 - BED/COM still are
            int halfL = isHB ? LED_HB_LEFT_NUM  : (num >> 1);            // this zone's left-arm length from center
            int halfR = isHB ? LED_HB_RIGHT_NUM : (num >> 1);            // this zone's right-arm length from center

            if (ta < halfL) {                                             // left edge still has steps remaining
                int L = LED::MotionZonePixel(z, ta);                     // left edge pixel at this step
                int dist = halfL - 1 - ta;                                // remaining distance to the center on this arm
                int target = baseBr;                                     // this step's target brightness, before falloff

                if (useDiv) {                                            // falloff shaping enabled
                    int effectiveDist = isHB ? (dist / hbScale) : dist;  // normalise HB's distance to match BED/COM's gradient
                    int reduction = (baseBr * (effectiveDist * 15)) / 100; // 15% reduction per effective-distance unit
                    target = baseBr - reduction;                         // apply the reduction
                    if (target < 0) target = 0;                          // clamp to zero
                }

                LED::setPixel(L, LED::State.TargetColor[L].r, LED::State.TargetColor[L].g, LED::State.TargetColor[L].b, target, false); // paint the left edge pixel directly
                stillMoving = true;                                       // still zipping
            }

            if (ta < halfR) {                                             // right edge still has steps remaining
                int R = LED::MotionZonePixel(z, num - 1 - ta);          // right edge pixel at this step
                int dist = halfR - 1 - ta;                                // remaining distance to the center on this arm
                int target = baseBr;                                     // this step's target brightness, before falloff

                if (useDiv) {                                            // falloff shaping enabled
                    int effectiveDist = isHB ? (dist / hbScale) : dist;  // normalise HB's distance to match BED/COM's gradient
                    int reduction = (baseBr * (effectiveDist * 15)) / 100; // 15% reduction per effective-distance unit
                    target = baseBr - reduction;                         // apply the reduction
                    if (target < 0) target = 0;                          // clamp to zero
                }

                LED::setPixel(R, LED::State.TargetColor[R].r, LED::State.TargetColor[R].g, LED::State.TargetColor[R].b, target, false); // paint the right edge pixel directly
                stillMoving = true;                                       // still zipping
            }
        }

        if (!stillMoving) {                                              // every zone's edges have reached the center
            S.phase++; S.paramA = 0; S.paramB = 0;                      // advance to the bloom phase, reset scratch
        } else {                                                        // still zipping
            S.paramA++; LED::Show();                                     // advance the step and flag a pending refresh
            APP::updDeltaColors();                                       // push the in-progress colours to the app
        }
    }
    else if (phase == 3) {                                             // final bloom to target across every pixel
        bool N = false;                                                  // true if any pixel is still stepping this tick
        for (int z = 0; z < 3; z++) {                                   // walk BED(0)/COM(1)/HB(2) zones
            if (z == 1 && isBedOnly) continue;                          // skip COM entirely in bed-only mode
            int num = LED::MotionZoneCount(z);                          // this zone's pixel count
            const bool isHB = (z == 2);                                  // HB's center isn't at num/2 - BED/COM still are
            int mid = isHB ? LED_HB_LEFT_NUM : (num >> 1);              // this zone's real center pivot

            for (int i = 0; i < num; i++) {                              // walk every pixel in this zone
                int p = LED::MotionZonePixel(z, i);                      // resolve this zone-relative index to a real LED index
                int dist = abs(i - mid);                                 // distance from this zone's center

                int target = baseBr;                                     // this pixel's target brightness, before falloff
                if (useDiv) {                                            // falloff shaping enabled
                    int effectiveDist = isHB ? (dist / hbScale) : dist;  // normalise HB's distance to match BED/COM's gradient
                    int reduction = (baseBr * (effectiveDist * 15)) / 100; // 15% reduction per effective-distance unit
                    target = baseBr - reduction;                         // apply the reduction
                    if (target < 0) target = 0;                          // clamp to zero
                }

                if (LED::TG_BRIGHTNESS_ToTargetColor(p, target, brInc, false)) { // step this pixel toward its target
                    N = true;                                             // still stepping
                }
            }
        }

        if (!N) {                                                       // every pixel has converged
            S.phase = SCHED::TASK_DONE;                                 // mark this task complete
        } else {                                                        // still blooming
            S.paramB++;                                                  // count this tick toward the safety cap
            if (S.paramB > MOTION_COLLISION_BLOOM_MAX_TICKS) {          // safety cap exceeded
                // Safety cap: at least one pixel (confirmed live: a single HB
                // pixel, reproducibly) can fail to converge here and leave N
                // true forever. That stalls this task in an endless per-tick
                // colour-sync resend - confirmed live to both starve the
                // command socket (multi-second command delays) and leak
                // ~40-50B/s of RAM (own-buffer never freed on the repeated
                // send), eventually crashing the board. Whatever pixel hasn't
                // converged by now gets snapped straight to its target instead
                // of stepped, so this phase always terminates.
                for (int z = 0; z < 3; z++) {                            // walk BED(0)/COM(1)/HB(2) zones
                    if (z == 1 && isBedOnly) continue;                  // skip COM entirely in bed-only mode
                    int num = LED::MotionZoneCount(z);                  // this zone's pixel count
                    const bool isHB = (z == 2);                          // HB's center isn't at num/2 - BED/COM still are
                    int mid = isHB ? LED_HB_LEFT_NUM : (num >> 1);      // this zone's real center pivot
                    for (int i = 0; i < num; i++) {                      // walk every pixel in this zone
                        int p = LED::MotionZonePixel(z, i);              // resolve this zone-relative index to a real LED index
                        int dist = abs(i - mid);                         // distance from this zone's center
                        int target = baseBr;                             // this pixel's target brightness, before falloff
                        if (useDiv) {                                    // falloff shaping enabled
                            int effectiveDist = isHB ? (dist / hbScale) : dist; // normalise HB's distance to match BED/COM's gradient
                            int reduction = (baseBr * (effectiveDist * 15)) / 100; // 15% reduction per effective-distance unit
                            target = baseBr - reduction;                 // apply the reduction
                            if (target < 0) target = 0;                  // clamp to zero
                        }
                        LED::State.CurrentBrightness[p] = target;        // snap this pixel's brightness directly to target
                        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, target, false); // repaint it at the snapped brightness
                    }
                }
                LED::Show();                                              // flag a pending refresh
                APP::updDeltaColors();                                    // push the snapped colours to the app
                S.phase = SCHED::TASK_DONE;                              // mark this task complete
            } else {                                                     // still within the safety budget
                LED::Show();                                              // flag a pending refresh
                APP::updDeltaColors();                                    // push the in-progress colours to the app
            }
        }
    }
}

/**
 * Off-fade sequencer: dims HB -> COM -> BED in order (LAMP excluded),
 * each zone reaching zero before the next starts. On completion, restores
 * MOTION::State.Status to motON (unless motAUTOOFF) and turns the
 * diffuser off if no other source is active.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — advances the zone-by-zone off-fade as a side effect.
 */
void T_EFFECT_MOTION_OFF(SCHED::TaskId taskId) {                   // dims HB->COM->BED sequentially, restores motion status
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                     // this task's private scratch state

    if (S.phase != SCHED::TASK_DONE) {                               // still fading down
        MOTION::State.Transitioning = true;                            // mark a transition in progress
        const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused
        bool zoneStillActive = false;                                   // true if the current zone is still fading

        int startIdx = 0;                                               // this zone's starting pixel index
        int endIdx = 0;                                                 // this zone's pixel count

        if (S.phase == 0) {                                             // HB zone
            startIdx = 0;                                                // start at HB's first pixel
            endIdx = LED_HB_NUM;                                        // cover every HB pixel
        } else if (S.phase == 1) {                                     // COM zone
            startIdx = 0;                                                // start at COM's first pixel
            endIdx = LED_COM_NUM;                                       // cover every COM pixel
        } else if (S.phase == 2) {                                     // BED zone
            startIdx = 0;                                                // start at BED's first pixel
            endIdx = LED_BED_NUM;                                       // cover every BED pixel
        }

        for (int i = startIdx; i < endIdx; i++) {                       // walk every pixel in the current zone
            int targetLed;                                              // resolved real LED index for this pixel

            if (S.phase == 0)      targetLed = LED::HB(i);              // resolve within HB
            else if (S.phase == 1) targetLed = LED::COM(i);             // resolve within COM
            else                   targetLed = LED::BED(i);             // resolve within BED

            if (LED::TG_BRIGHTNESS_ToCurrentColor(targetLed, 0, brInc, false)) { // step this pixel toward black
                zoneStillActive = true;                                  // still fading
            }
        }

        if (S.phase > 0) APP::updDeltaColors();                        // push in-progress colours once past HB (HB's own push happens on completion below)

        if (!zoneStillActive) {                                        // this zone has fully reached black
            if (S.phase == 0) {                                         // HB just finished
                APP::updDeltaColors();                                   // push HB's settled (black) colours to the app
            }

            S.phase++;                                                  // advance to the next zone
            if (S.phase > 2) {                                           // every zone has been faded
                S.phase = SCHED::TASK_DONE;                              // mark this task complete
            }
        }
    }

    if (MOTION::State.Status != motAUTOOFF) {                         // not an auto-off cycle
        MOTION::State.Status = motON;                                   // restore the idle armed state
        MOTION::State.AutoOffTime = 0;                                  // clear any stale auto-off deadline
    }

    LED::Show();                                                        // flag a pending refresh
    LISENS::ResetTime();                                                // reset the light sensor's sample timer

    if (S.phase == SCHED::TASK_DONE) {                                 // the off-fade has fully completed
        APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", "Status", "OFF (fade complete)"); // log completion
        APP::updStatus("LED::T_EFFECT_MOTION_OFF");                    // push the status change to the app
        APP::updDeltaColors();                                          // push the final (black) colours to the app
        MOTION::State.Transitioning = false;                            // clear the transition flag
        DIF::AutoOff();                                                  // shut the diffuser off if no other source is active
        SCHED::KillAllUnlocked();                                       // clear any stray unlocked tasks
    }
}

/**
 * Smoothly transitions every LED toward LED::State.TargetColor[]; self-kills
 * once no pixel needs further stepping.
 *
 * @param taskId This task's own scheduler id, used to self-kill on completion.
 * @returns void — steps every LED toward its target colour as a side effect.
 */
void T_MOTION_CHANGE_COLOR(SCHED::TaskId taskId) {                 // smoothly transitions every LED toward TargetColor
    bool N = false;                                                      // true if any LED is still stepping this tick
    const int limit = LED_NUM_TOTAL;                                    // total physical LED count
    const int brInc = LED::getLuxAdaptInc(1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */); // legacy step arg, now unused

    for (int ledN = 0; ledN < limit; ledN++) {                          // walk every physical LED
        if (LED::TG_COLOR(ledN, LED::State.TargetColor[ledN].r, LED::State.TargetColor[ledN].g, LED::State.TargetColor[ledN].b, brInc)) { // step this LED's colour toward its target
            LED::setPixel(ledN,
                        LED::State.CurrentColor[ledN].r,                // repaint with the stepped red channel
                        LED::State.CurrentColor[ledN].g,                // repaint with the stepped green channel
                        LED::State.CurrentColor[ledN].b,                // repaint with the stepped blue channel
                        LED::State.CurrentBrightness[ledN],             // keep the current brightness unchanged
                        false);                                          // don't force an immediate hardware push

            N = true;                                                    // still stepping
        }
    }

    if (N) {                                                            // at least one LED is still moving
        LED::Show();                                                     // flag a pending refresh
    } else {                                                             // every LED has converged
        SCHED::KillId(taskId);                                          // this task's job is done - kill it
        APP::updDeltaColors();                                           // push the final colours to the app
    }
}

/**
 * Live lux-adaptation nudge for motion's currently-lit zone (HB/COM/BED).
 * Only ever armed by LISENS::setLux() while MOTION::State.Transitioning is
 * false. Flat-targets every currently-lit pixel to the fresh
 * getLuxBrightness(EE_MOTION_BRIGHTNESS) ceiling rather than reconstructing
 * each on-effect's own falloff shape (picked back up on the next real
 * on-effect/off-fade). Deliberately a scoped self-kill only, never
 * KillAllUnlocked() - see 00_PLAN.md/02_REGRESSION.md's account of the
 * "motion stuck lit" incidents this design fixes.
 *
 * @param taskId This task's own scheduler id, used to self-kill.
 * @returns void — nudges the lit zone's brightness toward the fresh lux target as a side effect.
 */
void T_MOTION_LUX_BR_CHANGE(SCHED::TaskId taskId) {                // nudges lit motion zone brightness to fresh lux target
    if (MOTION::State.Transitioning) {                                 // a real on-effect/off-fade is running - defer to it
        SCHED::KillId(taskId);                                          // abandon this nudge, the active task owns brightness now
        return;                                                          // done for this tick
    }

    const int  brInc     = 1 /* was EE_MOTION_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS compute their own dynamic step */; // legacy step arg, now unused
    const int  newBaseBr = LED::getLuxBrightness(EE::Get(EE_MOTION_BRIGHTNESS)); // fresh lux-compensated target brightness
    const bool isBedOnly = (MOTION::State.Status == motBED);          // whether COM is excluded this cycle
    bool anyChanged = false;                                            // true if any lit pixel is still stepping this tick

    for (int z = 0; z < 3; z++) {                                       // walk BED(0)/COM(1)/HB(2) zones
        if (z == 1 && isBedOnly) continue;                              // skip COM entirely in bed-only mode
        const int totalNum = LED::MotionZoneCount(z);                  // this zone's pixel count

        for (int i = 0; i < totalNum; i++) {                            // walk every pixel in this zone
            const int p = LED::MotionZonePixel(z, i);                   // resolve this zone-relative index to a real LED index
            if (LED::State.CurrentBrightness[p] == 0) continue;        // skip unlit pixels - only nudge what's actually on

            if (LED::TG_BRIGHTNESS_ToCurrentColor(p, newBaseBr, brInc, false)) { // step this pixel toward the fresh target
                anyChanged = true;                                       // still stepping
            }
        }
    }

    if (anyChanged) {                                                  // at least one pixel is still moving
        LED::Show();                                                     // flag a pending refresh
    } else {                                                             // every lit pixel has converged
        SCHED::KillId(taskId);                                          // this nudge's job is done - kill it
    }
}

/**
 * Reads one motion sensor pin. MOTION_PIN_COM is active-HIGH,
 * MOTION_PIN_BED is active-LOW (inverted).
 *
 * @param p The pin number to read (MOTION_PIN_COM or MOTION_PIN_BED).
 * @returns 1 if the pin reads as active for its polarity, 0 otherwise (including any other pin).
 */
uint8_t PinStatus(int p) {                                          // reads one motion pin (COM active-high, BED active-low)
    if (p == MOTION_PIN_COM) {                                          // COM sensor, active-high
        return (digitalRead(MOTION_PIN_COM)) ? 1 : 0;                  // HIGH means active
    } else
    if (p == MOTION_PIN_BED) {                                          // BED sensor, active-low
        return (!digitalRead(MOTION_PIN_BED)) ? 1 : 0;                 // LOW means active (inverted)
    }

    return 0;                                                           // unrecognised pin - treat as inactive
}

const EffectHandler MOTION_ON_HANDLERS[] = {                        // dispatch table of motion-on sub-effects, indexed by EE_MOTION_ON_EFF
    T_EFFECT_MOTION_ON_Default_Wrapper,                                 // slot 0: symmetric center-out bloom (wrapped bool-returning default)
    T_EFFECT_MOTION_ON_1_FromMiddle,                                    // slot 1: center-out one-step-at-a-time expansion
    T_EFFECT_MOTION_ON_2_LineMoving,                                    // slot 2: left-right-then-bloom scan
    T_EFFECT_MOTION_ON_3_Random,                                        // slot 3: random-order LED-by-LED fade-in
    T_EFFECT_MOTION_ON_4_Cascade,                                       // slot 4: HB fast scan then zone bloom
    T_EFFECT_MOTION_ON_5_TheCollision                                   // slot 5: edges zip inward then bloom
};
const int MOTION_ON_HANDLERS_COUNT = sizeof(MOTION_ON_HANDLERS) / sizeof(MOTION_ON_HANDLERS[0]); // number of registered motion-on sub-effects

/**
 * DIAG_HEALTH CAT_MOTION - logs this module's full state: wiring/config,
 * EE-backed settings, live detection state, and the trigger log ring
 * buffer.
 *
 * @returns void — logs the MOTION diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    static const char* const MOTION_NAME[] = { "AUTOOFF", "OFF", "ON", "COM", "BED" }; // status id -> display name, in flash

    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "==== MOTION  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Com pin [%d] bed pin [%d]", MOTION_PIN_COM, MOTION_PIN_BED); // report com pin, bed pin
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Check every [%d] ms time fix [%d] ms", MOTION_CHECK_TIME, MOTION_TIME_FIX); // report check every, time fix
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Log slots [%d] collision bloom max ticks [%d]", MOTION_LOG_INDEX_MAX, MOTION_COLLISION_BLOOM_MAX_TICKS); // report log slots, collision bloom max ticks

    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "==== MOTION  settings ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Brightness [%d] on time [%d] s on effect [%d]", // report brightness, on time, on effect
        EE::Get(EE_MOTION_BRIGHTNESS), EE::Get(EE_MOTION_ON_TIME), EE::Get(EE_MOTION_ON_EFF));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Random colour [%s] divide brightness [%s]", // report random colour, divide brightness
        EE::Get(EE_MOTION_RANDOM_COLOR) ? "ON" : "OFF", EE::Get(EE_MOTION_DIVIDE_BRIGHTNESS) ? "ON" : "OFF");
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Renew colour [%d] s auto-off after [%d] min", // report renew colour, auto-off after
        EE::Get(EE_MOTION_RENEW_COLOR_TIME), EE::Get(EE_MOTION_AUTO_OFF_TIME));

    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "==== MOTION  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Status [%s] trigger [%s] transitioning [%s]", // report status, trigger, transitioning
        (MOTION::State.Status < 5) ? MOTION_NAME[MOTION::State.Status] : "?", MOTION::State.Trigger ? "yes" : "no", MOTION::State.Transitioning ? "yes" : "no");
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Colour [%d,%d,%d]", MOTION::State.Color.r, MOTION::State.Color.g, MOTION::State.Color.b); // report colour
    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Last trigger [%lu] ms ago last check [%lu] ms ago colour renewed [%lu] ms ago", // report last trigger, last check, colour renewed
        TimeNow - MOTION::State.TriggerTime, TimeNow - MOTION::State.LastCheck, TimeNow - MOTION::State.LastChangeColor);
    if (MOTION::State.AutoOffTime) {                                  // the auto-off timer is running
        APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Auto-off in [%ld] ms", (long)(MOTION::State.AutoOffTime - TimeNow)); // report auto-off in
    } else {                                                          // timer not running
        APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "Auto-off armed [OFF]"); // report the auto-off timer is not running
    }

    APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "==== MOTION  trigger log ===="); // section header
    for (int i = 0; i < MOTION_LOG_INDEX_MAX; i++) {                  // every log entry
        if (MOTION::State.LOG[i].epoch == 0) continue;                // never used, skip
        const uint32_t ep = MOTION::State.LOG[i].epoch;               // its timestamp
        const uint8_t  by = MOTION::State.LOG[i].TriggerBy;           // what triggered it
        APP::termMsgLog(APP_LOG_INF, APP_SRC_MOTION, "MOTION", __func__, "[%s%d:%s%d:%s%d] [%s%d-%s%d-%d] by [%s]", // report one trigger: when and by which sensor
            TIMEVAL(hour(ep)), TIMEVAL(minute(ep)), TIMEVAL(second(ep)),
            TIMEVAL(day(ep)), TIMEVAL(month(ep)), year(ep),
            (by < 5) ? MOTION_NAME[by] : "?");
    }
}

} // namespace MOTION
