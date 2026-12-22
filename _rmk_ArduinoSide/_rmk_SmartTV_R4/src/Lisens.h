#pragma once                                                          // include this header only once per source file
/**
 * File: Lisens.h
 * Description: Ambient light sensor sampling, lux-level hysteresis state
 *              machine, and the single choke point (setLux) that arms
 *              lux-driven transitions per active source. Ported 1:1 from
 *              _FuZzAPP_SmartTV_R4.ino's LISENS namespace (~260 lines).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for the periodic Check() task

namespace LISENS {                                                      // ambient light sensor subsystem namespace

void Setup();                                                           // inits the sensor pin/ADC, takes the first sample, schedules Check()
void Check(SCHED::TaskId taskId);                                       // periodic sample task - reads lux, applies hysteresis, calls setLux() on change
void setLux(int newLux);                                                // single choke point - updates the lux level and arms every lux-driven transition
void ResetTime();                                                       // resets the sample timer (called by effects that just repainted, to avoid a stale re-sample)

void Debug();                                                           // DIAG_HEALTH CAT_LISENS - logs this module's full state, see Diag.cpp

} // namespace LISENS
