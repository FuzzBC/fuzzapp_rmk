#pragma once                                                          // include this header only once per source file
/**
 * File: Motion.h
 * Description: PIR detection/debounce, motion-on master task plus 6
 *              on-effects (index 0 is a thin wrapper around the
 *              bool-returning Default effect, matching the original's
 *              file-local wrapper), the off-fade sequencer, and two
 *              standalone colour/lux-nudge tasks. Ported 1:1 from
 *              _FuZzAPP_SmartTV_R4.ino's MOTION namespace (~1224 lines).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for every task-shaped function below

namespace MOTION {                                                      // motion-sensor subsystem namespace

void Status();                                                          // debounces PIR pins, starts/renews/holds a motion-on cycle
uint8_t PinStatus(int p);                                               // reads one motion sensor pin (COM active-high, BED active-low)

void T_EFFECT_MOTION_ON(SCHED::TaskId taskId);                         // motion-on master task - fades in then dispatches the configured sub-effect
bool T_EFFECT_MOTION_ON_Default();                                     // default sub-effect - symmetric center-out brightness bloom
void T_EFFECT_MOTION_ON_Default_Wrapper(SCHED::TaskId taskId);         // wraps the bool-returning default effect into the shared task signature
void T_EFFECT_MOTION_ON_1_FromMiddle(SCHED::TaskId tID);               // sub-effect 1: zones expand center-out one step at a time
void T_EFFECT_MOTION_ON_2_LineMoving(SCHED::TaskId tID);               // sub-effect 2: zones scan left-to-right then right-to-left then bloom
void T_EFFECT_MOTION_ON_3_Random(SCHED::TaskId tID);                   // sub-effect 3: random-order LED-by-LED fade-in
void T_EFFECT_MOTION_ON_4_Cascade(SCHED::TaskId tID);                  // sub-effect 4: HB fast inward scan then zone bloom outward
void T_EFFECT_MOTION_ON_5_TheCollision(SCHED::TaskId tID);             // sub-effect 5: zone edges zip inward to center then bloom

void T_EFFECT_MOTION_OFF(SCHED::TaskId taskId);                        // off-fade sequencer - dims HB->COM->BED, restores motion status
void T_MOTION_CHANGE_COLOR(SCHED::TaskId taskId);                      // smoothly transitions every LED toward TargetColor (colour renewal)
void T_MOTION_LUX_BR_CHANGE(SCHED::TaskId taskId);                     // live lux-adaptation nudge for the currently-lit zone

// Registration table (replaces MOTION_ON_HANDLERS[] in the original DEF.h).
typedef void (*EffectHandler)(SCHED::TaskId);                          // shared task-callback signature for every motion-on sub-effect
extern const EffectHandler MOTION_ON_HANDLERS[];                       // dispatch table for the 6 motion-on sub-effects
extern const int MOTION_ON_HANDLERS_COUNT;                             // number of registered motion-on sub-effects

void Debug();                                                           // DIAG_HEALTH CAT_MOTION - logs this module's full state, see Diag.cpp

} // namespace MOTION
