#pragma once                                                          // include this header only once per source file
/**
 * File: Bme.h
 * Description: BME280 temperature/humidity sensor driver (I2C, probed at
 *              0x76/0x77). Ported 1:1 from _FuZzAPP_SmartTV_R4.ino's BME
 *              namespace (~142 lines).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for the periodic Check() task

namespace BME {                                                         // BME280 sensor subsystem namespace

void Setup();                                                           // probes I2C 0x76/0x77, inits the sensor, takes the first read, schedules Check()
void Check(SCHED::TaskId taskId);                                       // periodic temp/humidity read, pushes an app update on change

void Debug();                                                           // DIAG_HEALTH CAT_BME - logs this module's full state, see Diag.cpp

} // namespace BME
