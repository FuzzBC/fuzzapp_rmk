#pragma once                                                          // include this header only once per source file
/**
 * File: Tv.h
 * Description: TV power-pin detection, on/off master tasks, 12 on-effects,
 *              4 HB on-transition helpers (distinct from Hb.cpp's 14 IDLE
 *              effects - these run only during the TV-on animation), and 8
 *              off-effects. Ported 1:1 from _FuZzAPP_SmartTV_R4.ino's TV
 *              namespace (~2065 lines).
 *
 *              The #ifdef ENABLE_LOG_ANIME_INFO / PRNT::_print(...)
 *              diagnostic blocks present throughout the original are
 *              dropped, matching the precedent set in Led.cpp's port - they
 *              were debug-only (compiled out by default) and carry no
 *              externally observable behaviour (00_PLAN.md SS9,
 *              02_REGRESSION.md fidelity bar covers observable behaviour
 *              only).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for every task-shaped function below

namespace TV {                                                          // TV power/lighting-sequence subsystem namespace

void Status();                                                          // debounces the TV power-sense pin, starts on()/off() on a confirmed edge
void On();                                                              // starts the TV-on master task
void Off();                                                             // starts the TV-off master task
void LogPush(bool event, int pinBefore, int pinAtTrigger);             // pushes one entry to the TV power-event log ring

void T_EFFECT_TV_ON(SCHED::TaskId taskId);                             // TV-on dispatcher - fades in then routes to the configured sub-effect
void T_EFFECT_TV_ON_Default(SCHED::TaskId tID);                        // on-effect: default fade-in bloom
void T_EFFECT_TV_ON_1_RandomStatic(SCHED::TaskId tID);                 // on-effect 1: random static flicker settling to target
void T_EFFECT_TV_ON_2_MidToOutSep(SCHED::TaskId tID);                  // on-effect 2: zones bloom center-out separately
void T_EFFECT_TV_ON_3_MidToOutAll(SCHED::TaskId tID);                  // on-effect 3: all zones bloom center-out together
void T_EFFECT_TV_ON_4_5_HalfRun(SCHED::TaskId tID);                    // on-effects 4/5: half-strip running sweep (shared implementation)
void T_EFFECT_TV_ON_6_7_MidToExt(SCHED::TaskId tID);                   // on-effects 6/7: center-to-extremity sweep (shared implementation)
void T_EFFECT_TV_ON_8_ComEffect(SCHED::TaskId tID);                    // on-effect 8: COM-zone-led sequence
void T_EFFECT_TV_ON_9_QuadPointHB(SCHED::TaskId tID);                  // on-effect 9: four-point HB convergence
void T_EFFECT_TV_ON_10_LiquidFill(SCHED::TaskId tID);                  // on-effect 10: liquid-fill style rising level
void T_EFFECT_TV_ON_11_PixelBoot(SCHED::TaskId tID);                   // on-effect 11: per-pixel boot-up sequence

// HB on-transition helpers - run only while T_EFFECT_TV_ON is active,
// dispatched by HB_ON_HANDLERS[] alongside the TV sub-effect each tick.
void T_EFFECT_H_FadeOn(SCHED::TaskId tID);                             // HB helper: plain fade-on alongside the TV effect
void T_EFFECT_H_CenterBloom(SCHED::TaskId tID);                        // HB helper: center-out bloom alongside the TV effect
void T_EFFECT_H_LinearSweep(SCHED::TaskId tID);                        // HB helper: linear end-to-end sweep alongside the TV effect
void T_EFFECT_H_QuadPoint(SCHED::TaskId tID);                          // HB helper: four-point convergence alongside the TV effect

void T_EFFECT_TV_OFF(SCHED::TaskId taskId);                            // TV-off dispatcher - routes to the configured sub-effect
void T_EFFECT_TV_OFF_Default(SCHED::TaskId tID);                       // off-effect: default fade-out
void T_EFFECT_TV_OFF_1_DelayWTvOff(SCHED::TaskId tID);                 // off-effect 1: delayed fade timed with the TV's own power-down
void T_EFFECT_TV_OFF_2_DelayAll(SCHED::TaskId tID);                    // off-effect 2: uniform delay before fading every zone
void T_EFFECT_TV_OFF_3_SlowTvSequential(SCHED::TaskId tID);            // off-effect 3: slow zone-by-zone sequential fade
void T_EFFECT_TV_OFF_4_5_Countdown(SCHED::TaskId tID);                 // off-effects 4/5: countdown-style fade (shared implementation)
void T_EFFECT_TV_OFF_6_RandomHalf(SCHED::TaskId tID);                  // off-effect 6: random-half fade-out
void T_EFFECT_TV_OFF_7_QuadPointHB(SCHED::TaskId tID);                 // off-effect 7: four-point HB convergence, reversed for fade-out

// Registration tables (replace TV_ON_HANDLERS[]/HB_ON_HANDLERS[]/
// TV_OFF_HANDLERS[] in the original DEF.h).
typedef void (*EffectHandler)(SCHED::TaskId);                          // shared task-callback signature for every TV/HB effect
extern const EffectHandler TV_ON_HANDLERS[];                           // dispatch table for the 12 TV-on sub-effects
extern const int TV_ON_HANDLERS_COUNT;                                 // number of registered TV-on sub-effects
extern const EffectHandler HB_ON_HANDLERS[];                           // dispatch table for the 4 HB on-transition helpers
extern const int HB_ON_HANDLERS_COUNT;                                 // number of registered HB on-transition helpers
extern const EffectHandler TV_OFF_HANDLERS[];                          // dispatch table for the 8 TV-off sub-effects
extern const int TV_OFF_HANDLERS_COUNT;                                // number of registered TV-off sub-effects

void Debug();                                                           // DIAG_HEALTH CAT_TV - logs this module's full state, see Diag.cpp

} // namespace TV
