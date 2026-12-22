#pragma once                                                          // include this header only once per source file
/**
 * File: Hb.h
 * Description: The 14 heartbeat-strip idle effects plus the
 *              dispatcher/start/end control functions. Ported 1:1 from
 *              _FuZzAPP_SmartTV_R4.ino's HB namespace (~593 lines). No "ECG-
 *              trace" effect exists in the source - confirmed absent, see
 *              _rmk_docs/02_REGRESSION.md A.5; adding one is new work
 *              pending a reference (00_PLAN.md SS9 R11), not part of this
 *              port.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for every task-shaped function below

namespace HB {                                                          // heartbeat idle-effect subsystem namespace

void StartEffect(bool silent, bool reset, bool fast);                  // (re)arms the configured idle effect from EE_HB_EFFECT
void EndTask();                                                         // stops the currently-running HB effect task
void T_EFFECT_HB(SCHED::TaskId taskId);                                // dispatcher - routes each tick to the configured effect via EFFECT_HANDLERS[]
void T_EFFECT_HB_1_WhiteMove(SCHED::TaskId taskId);                    // effect 1: a white dot travels the strip
void T_EFFECT_HB_2_Heartbeat(SCHED::TaskId taskId);                    // effect 2: double-pulse heartbeat brightness envelope
void T_EFFECT_HB_3_RandomFade(SCHED::TaskId taskId);                   // effect 3: random per-pixel fade in/out
void T_EFFECT_HB_4_TravelingShadow(SCHED::TaskId taskId);              // effect 4: a dark band travels over a lit background
void T_EFFECT_HB_5_ExpandingRaindrops(SCHED::TaskId taskId);           // effect 5: expanding rings from random origin points
void T_EFFECT_HB_6_Colors(SCHED::TaskId taskId);                       // effect 6: slow whole-strip colour cycle
void T_EFFECT_HB_7_ShootingStarRandom(SCHED::TaskId taskId);           // effect 7: a bright head with a fading trail, random direction
void T_EFFECT_HB_8_RandomSparklingPop(SCHED::TaskId taskId);           // effect 8: random sparkle pops over a dim background
void T_EFFECT_HB_9_GlidingAurora(SCHED::TaskId taskId);                // effect 9: slow gliding aurora-style colour bands
void T_EFFECT_HB_10_TheGlitchMatrix(SCHED::TaskId taskId);             // effect 10: matrix-style falling glitch columns
void T_EFFECT_HB_11_StochasticPlasma(SCHED::TaskId taskId);            // effect 11: noise-driven plasma colour field
void T_EFFECT_HB_12_DigitalRain(SCHED::TaskId taskId);                 // effect 12: falling digital-rain streaks
void T_EFFECT_HB_13_DualPulse(SCHED::TaskId taskId);                   // effect 13: two independent pulsing points
void T_EFFECT_HB_14_RainbowWavePulse(SCHED::TaskId taskId);            // effect 14: travelling rainbow wave with pulse envelope

// Registration table (replaces HB_EFFECT_HANDLERS[] in the original DEF.h) -
// one row per effect, EE_HB_EFFECT (1-14) indexes it directly (idx-1).
typedef void (*EffectHandler)(SCHED::TaskId);                          // shared task-callback signature for every HB effect
extern const EffectHandler EFFECT_HANDLERS[];                          // dispatch table, indexed by EE_HB_EFFECT-1
extern const int EFFECT_HANDLERS_COUNT;                                // number of registered effects (14)

void Debug();                                                           // DIAG_HEALTH CAT_HB - logs this module's full state, see Diag.cpp

} // namespace HB
