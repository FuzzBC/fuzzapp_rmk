#pragma once // include this header at most once per translation unit
// File: Buzzer.h
// Description: buzzer confirmation detection. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's BUZZ namespace. See _rmk_docs/00_PLAN.md SS9 R4:
//              this is a 2-strike behavioural heuristic, not real tone discrimination -
//              kept exactly as production pending verification against real hardware.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types

namespace BUZZ {                                                      // buzzer listener module

void buzzerFinalizeBurst();                                             // dispatch completed beep burst (1=confirm, >1=shutdown)
void tickBuzzer();                                                       // sample buzzer ADC, detect tone envelope and bursts

} // namespace BUZZ
