#pragma once // include this header at most once per translation unit
// File: Log.h
// Description: debug output sink (Serial + Telnet), formatting, console reports.
//              Ported 1:1 from _FuZzAPP_Diffuser.ino's LOG namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types/String

namespace LOG {                                                       // log output module

void cmdDebugInfo();                                                     // print full state dump (network/diffuser/strip/usage)
void cmdHelp();                                                          // print console command list
void cmdQuickStatus();                                                   // print short power/mode/parfum/strip summary
void dbgPrintf_P(PGM_P fmt, ...);                                     // printf-style wrapper over dbgWrite, format string in flash
void dbgWrite(const char *buf);                                         // write buffer to Serial and Telnet
void dbgPrintln_P(PGM_P s);                                           // write a flash string plus newline to the sinks


// LITE - always emitted: state changes, commands that did something, errors,
// boot/network events. Use vlogMsg() (Globals.h macro) for VERBOSE-only lines.
void logMsg_P(PGM_P tag, PGM_P fmt, ...);                             // tagged, level-inferred log line, both strings in flash

void telnetWrite(const char *buf);                                      // write buffer to Telnet client, LF to CRLF
const char* uptimeStr(unsigned long ms);                              // format ms as "Dd HHh MMm SSs"
const char* secondsStr(uint32_t s);                                   // same layout from seconds, no 49-day overflow

}                                                                     // namespace LOG

// On the ESP8266 every plain string literal is copied to RAM at boot. These
// macros keep the usual LOG::logMsg("TAG", "text %d", x) call style but place
// both literals in flash. Arguments (x) may be normal RAM strings; tag and
// format must be literals.
#define logMsg(tag, fmt, ...) logMsg_P(PSTR(tag), PSTR(fmt), ##__VA_ARGS__) // flash-string front end of logMsg_P()
#define dbgPrintf(fmt, ...) dbgPrintf_P(PSTR(fmt), ##__VA_ARGS__)     // flash-string front end of dbgPrintf_P()
#define dbgPrintln(s) dbgPrintln_P(PSTR(s))                           // flash-string front end of dbgPrintln_P()
