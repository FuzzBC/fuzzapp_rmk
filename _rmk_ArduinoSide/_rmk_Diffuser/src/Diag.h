#pragma once // include this header at most once per translation unit
// File: Diag.h
// Description: Link A read-only diagnostics (DIAG_HEALTH / DIAG_PARFUM_TRACE
//              opcodes). Ported from _FuZzAPP_Diffuser.ino's DIAG namespace. The old '!'-
//              marker text-collision workaround is gone - the new protocol dispatches by
//              opcode, not by sniffing the first character of ASCII text, so the
//              collision it guarded against structurally can't happen anymore. Replies
//              go out as one or more LOG (0x03) telemetry frames instead of raw text.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types

namespace DIAG {                                                      // diagnostic reports module

void health();                                                          // send one-shot subsystem health summary
void parfumTrace();                                                     // send detailed parfum state trace

} // namespace DIAG
