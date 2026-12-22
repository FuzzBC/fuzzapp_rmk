#pragma once // include this header at most once per translation unit
// File: Parfum.h
// Description: timed insist dispense mode. Ported from _FuZzAPP_Diffuser.ino's
//              PARFUM namespace. See _rmk_docs/00_PLAN.md SS9 R3: the original header
//              claimed the requested mode (E) is always coerced to 10 SEC - that coercion
//              never existed in the actual code. This port preserves the REAL (uncoerced)
//              behaviour and drops the false claim from the comments; PARFUM_DIF_MODE/E
//              are honoured as requested.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types
#include "../_rmk_Diffuser_DEF.h"                                       // PARFUM_DIF_MODE default constant

namespace PARFUM {                                                    // parfum window module

uint16_t parfumRemainingMin();                                          // compute minutes remaining in active parfum window
bool parfumStart(uint16_t minutes, uint8_t mode = PARFUM_DIF_MODE);   // start timed insist-dispense window
bool parfumStop(const char *reason, bool naturalExpiry = false);      // stop parfum, apply queued/prior mode or shut down
void tickParfum();                                                       // check timer expiry, trigger natural stop

} // namespace PARFUM
