#pragma once // include this header at most once per translation unit
// File: Test.h
// Description: self-test command ("T", DIF_TEST_MODE builds only). Ported 1:1
//              from _FuZzAPP_Diffuser.ino's TEST namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types
// Must come before the #ifdef below - DIF_TEST_MODE is defined in here, and
// a translation unit can't "discover" a macro by including its definition
// AFTER already having checked #ifdef for it (confirmed live: Test.cpp's
// entire body, including its own later include of this same header,
// silently compiled away to nothing without this line - a link error on
// the missing runSelfTest symbol, not a compile error, made it non-obvious).
#include "../_rmk_Diffuser_DEF.h"                                       // defines DIF_TEST_MODE, gating this header's declaration below

#ifdef DIF_TEST_MODE                                                  // test build only
namespace TEST {                                                      // self-test module
void runSelfTest();                                                     // sweep every console command and opcode as self-test
} // namespace TEST
#endif                                                                // end of the test-build part
