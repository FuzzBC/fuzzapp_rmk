#pragma once // include this header at most once per translation unit
// File: Telnet.h
// Description: console (Serial + Telnet, port 23). Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's TELNET namespace - this one is real and already
//              works, unlike the SmartTV's (see _rmk_docs/00_PLAN.md SS9 R1).
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types/String

namespace TELNET {                                                    // Telnet console module

void handleCmd(const char *line);                                     // parse and dispatch one console command line
void tickSerial();                                                    // collect Serial input without blocking, dispatch full lines
void tickTelnet();                                                       // accept Telnet client, read/dispatch incoming lines

} // namespace TELNET
