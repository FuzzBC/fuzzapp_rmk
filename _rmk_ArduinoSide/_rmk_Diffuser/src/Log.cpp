// File: Log.cpp
// Description: debug output sink (Serial + Telnet), formatting, console reports.
//              Ported 1:1 from _FuZzAPP_Diffuser.ino's LOG namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include "Log.h"                                                        // this module's own declarations
#include "Globals.h"                                                    // extern global state (g_powered, g_mode, etc.)
#include "ModeButton.h"                                                 // MODE::modeName()
#include "Strip.h"                                                      // STRIP::stripStatusCode()/stripStatusName()
#include "Usage.h"                                                      // USAGE::averageRefillCycleSec()
#include "Parfum.h"                                                     // PARFUM::parfumRemainingMin()
#include "../_rmk_Diffuser_DEF.h"                                       // compile-time constants (OTA_HOSTNAME, REFILL_HISTORY_SIZE, ...)
#include <stdarg.h>                                                     // va_list/va_start/va_end for printf-style formatting
#include <ctype.h>                                                      // tolower() for case-insensitive keyword matching
#include <string.h>                                                    // strlen()/strstr() for text formatting/matching

namespace LOG {                                                       // log output module

/**
 * Writes a string followed by a newline to both debug sinks.
 *
 * @param s Null-terminated string to write.
 * @returns void.
 */
void dbgPrintln_P(PGM_P s) {                                          // writes a string followed by a newline to both debug sinks
    char buf[200];                                                    // RAM copy, the sinks cannot read flash directly
    strncpy_P(buf, s, sizeof(buf) - 2);                               // copy the text, keeping room for newline and terminator
    buf[sizeof(buf) - 2] = '\0';                                      // terminate even if the text was cut
    strcat(buf, "\n");                                                // add the line ending
    dbgWrite(buf);                                                    // write the finished line to both sinks
}

/**
 * Serial/Telnet "D" command - full diffuser/strip/buzzer/network debug dump.
 *
 * @returns void.
 */
void cmdDebugInfo() {                                                 // serial/Telnet "D" command
    dbgPrintln("──────── DEBUG INFO ────────");                       // section banner
    dbgPrintf ("%-14s: %s\n", "Firmware", OTA_HOSTNAME);              // OTA hostname identifies this build
    dbgPrintf ("%-14s: %s\n", "Uptime", uptimeStr(millis()));         // time since boot
    dbgPrintln("── Network ──");                                       // sub-section banner
    dbgPrintf ("%-14s: %s\n", "WiFi", WiFi.status() == WL_CONNECTED ? "connected" : "DOWN"); // current WiFi link state
    dbgPrintf ("%-14s: %d dBm\n", "Signal", (int)WiFi.RSSI());        // received signal strength
    dbgPrintf ("%-14s: %s\n", "IP", WiFi.localIP().toString().c_str()); // assigned local IP address
    dbgPrintf ("%-14s: %s\n", "MAC", WiFi.macAddress().c_str());     // this device's MAC address
    dbgPrintf ("%-14s: %u B\n", "Free heap", (unsigned)ESP.getFreeHeap()); // remaining free heap, for leak-watching
    dbgPrintln("── Diffuser ──");                                      // sub-section banner
    dbgPrintf ("%-14s: %s\n", "Power", g_powered ? "ON" : "OFF");    // whether the diffuser is considered powered
    dbgPrintf ("%-14s: %s%s\n", "Mode", MODE::modeName(g_mode),      // current mode name, plus an out-of-water flag if set
               g_outOfWater ? "  [OUT OF WATER]" : "");
    dbgPrintf ("%-14s: last settings=%s (have=%s)   retried=%s\n", "Auto-retry", // most recent applied Dn payload and its retry state
               MODE::modeName(g_lastDnMode), g_haveLastDn ? "yes" : "no", g_shutdownRetried ? "yes" : "no");
    if (g_parfumActive) {                                               // a timed parfum window is currently running
        dbgPrintf("%-14s: ACTIVE - %u/%u min remaining\n", "Parfum", PARFUM::parfumRemainingMin(), g_parfumSetMin); // remaining vs configured duration
        if (g_parfumPendingKind == PARFUM_PEND_ON)                    // a turn-on command is queued behind the timer
            dbgPrintf("%-14s: turn on -> %s\n", "Parfum queue", MODE::modeName(g_parfumPendingMode)); // report the queued target mode
        else if (g_parfumPendingKind == PARFUM_PEND_OFF)              // a turn-off command is queued behind the timer
            dbgPrintf("%-14s: turn off\n", "Parfum queue");           // report the queued turn-off
        else if (g_parfumHavePrevDn)                                   // nothing queued, but a prior mode was captured to restore
            dbgPrintf("%-14s: none - expiry reverts to %s\n", "Parfum queue", MODE::modeName(g_parfumPrevMode)); // report the restore target
        else                                                             // nothing queued, and no prior mode captured
            dbgPrintf("%-14s: none - expiry shuts down (no prior mode)\n", "Parfum queue"); // report the shutdown-on-expiry outcome
    } else                                                               // no parfum window active
        dbgPrintf("%-14s: inactive\n", "Parfum");                     // report the inactive state
    if (g_modeTargetActive)                                            // a mode-button press sequence is in progress
        dbgPrintf("%-14s: -> %s, %s\n", "Targeting", MODE::modeName(g_modeTarget), // report the target mode and press state
                  g_modePending ? "press sent, awaiting buzzer" : "advancing");
    dbgPrintf ("%-14s: env=%.1f   active=%s   burst=%u   quiet=%u   totalBeeps=%lu\n", "Buzzer", // buzzer envelope-follower internal state
               g_buzEnv, g_buzToneActive ? "yes" : "no", g_buzBurst, g_buzQuiet, g_buzTotalCount);
    dbgPrintln("── Strip ──");                                          // sub-section banner
    uint8_t code = STRIP::stripStatusCode();                          // encoded current strip mode/effect
    dbgPrintf ("%-14s: %u (%s)   dual=%s\n", "Status", code, STRIP::stripStatusName(code), g_effectDual ? "yes" : "no"); // decoded status name and dual-colour flag
    dbgPrintf ("%-14s: %u/255\n", "Brightness", g_stripBrightness);  // current brightness scale
    dbgPrintf ("%-14s: %ums/frame\n", "Speed", g_effectTickMs);      // current animated-effect frame period
    dbgPrintf ("%-14s: #%02X%02X%02X\n", "Base1", g_effectBase1.r, g_effectBase1.g, g_effectBase1.b); // primary effect seed colour
    dbgPrintf ("%-14s: #%02X%02X%02X\n", "Base2", g_effectBase2.r, g_effectBase2.g, g_effectBase2.b); // secondary effect seed colour
    dbgPrintf ("%-14s: %s\n", "No-water alert", g_oowAlertActive ? "active" : "no"); // whether the out-of-water chase alert is running
    dbgPrintf ("%-14s: %s\n", "WiFi seq", g_wifiConnecting ? "connecting" : "idle"); // whether the WiFi-connecting cue is active
    dbgPrintln("── Usage ──");                                          // sub-section banner
    dbgPrintf ("%-14s: %s (effective, mode-weighted)\n", "Since refill", secondsStr(g_usageAccumSec)); // accumulated usage time since last refill
    dbgPrintf ("%-14s: %u/%u cycles   avg=%s   lifetime refills=%lu\n", "History", // refill-history summary
               g_refillHistoryCount, REFILL_HISTORY_SIZE,
               secondsStr(USAGE::averageRefillCycleSec()), g_totalRefillCount); // average cycle and lifetime refill count
    if (g_refillHistoryCount > 0) {                                    // enough history exists to estimate a remaining time
        uint32_t avg = USAGE::averageRefillCycleSec();                // average historical cycle duration
        dbgPrintf("%-14s: %s remaining until next refill (at current mode's rate)\n", "Estimate", // estimated time until the next refill is due
                  avg > g_usageAccumSec ? secondsStr(avg - g_usageAccumSec) : "due now"); // remaining time, or overdue
    }
    {                                                                     // scoped block - EEPROM-save timing locals don't need to escape
        unsigned long sinceSaveMs  = millis() - g_usageLastSaveMs;    // time since the last successful EEPROM save
        unsigned long sinceCheckMs = millis() - g_usageLastCheckMs;  // time since the last checkpoint check
        unsigned long nextCheckMs  = (sinceCheckMs < USAGE_EEPROM_CHECKPOINT_MS) // time remaining until the next checkpoint check
                                    ? (USAGE_EEPROM_CHECKPOINT_MS - sinceCheckMs) : 0UL;
        bool dirty = (g_usageAccumSec != g_usageLastSavedAccumSec); // whether unsaved usage changes are pending
        dbgPrintf("%-14s: last save %s ago (%s)\n", "EEPROM", uptimeStr(sinceSaveMs), // time since last save and whether it's stale
                  dirty ? "unsaved change pending" : "up to date, nothing to save");
        dbgPrintf("%-14s  next checkpoint in %s (skipped if still unchanged; sooner if a refill finalizes)\n", "", // time until the next periodic checkpoint
                  uptimeStr(nextCheckMs));
    }
    dbgPrintln("─────────────────────────────");                      // closing banner
}

/**
 * Serial/Telnet "H"/"?" command - prints the console command reference.
 *
 * @returns void.
 */
void cmdHelp() {                                                      // serial/Telnet "H"/"?" command
    dbgPrintln("──────── COMMANDS ────────");                         // section banner
    dbgPrintln("M0-M4      Drive diffuser to mode (M0 = off, long-press shutdown)"); // mode-select command
    dbgPrintln("P<min>     Parfum mode: P30 = insist 30 min (1-360), P0 = cancel + off"); // parfum command
    dbgPrintln("E          Cycle to next animated strip effect");     // effect-cycle command
    dbgPrintln("Crrggbb    Set solid strip colour (manual test - full brightness)"); // manual colour-set command
    dbgPrintln("S          Quick status (mode / strip)");             // quick-status command
    dbgPrintln("D          Debug info (full state dump - mode, strip, buzzer, WiFi)"); // full debug-dump command
#ifdef DIF_TEST_MODE                                                  // test build only
    dbgPrintln("T          Run self-test - sweeps every command (no WiFi/OTA), verbose"); // self-test command, test builds only
#endif                                                                // end of the test-build part
    dbgPrintln("? or H     This help");                                // help command
    dbgPrintln("Q          Close this telnet session (telnet only)"); // telnet-quit command
    dbgPrintln("──────────────────────────");                         // closing banner
}

/**
 * Serial/Telnet "S" command - prints a short power/mode/parfum/strip summary.
 *
 * @returns void.
 */
void cmdQuickStatus() {                                               // serial/Telnet "S" command
    dbgPrintf ("%-8s: %s\n", "Power", g_powered ? "ON" : "OFF");     // whether the diffuser is considered powered
    dbgPrintf ("%-8s: %s%s\n", "Mode", MODE::modeName(g_mode), g_outOfWater ? "  [OUT OF WATER]" : ""); // current mode name plus out-of-water flag
    if (g_parfumActive)                                                // a timed parfum window is currently running
        dbgPrintf("%-8s: ACTIVE - %u min remaining\n", "Parfum", PARFUM::parfumRemainingMin()); // report remaining minutes
    uint8_t code = STRIP::stripStatusCode();                          // encoded current strip mode/effect
    dbgPrintf ("%-8s: %s\n", "Strip", STRIP::stripStatusName(code)); // decoded status name
}

/**
 * printf-style wrapper over dbgWrite() - formats into a stack buffer, then writes it.
 *
 * @param fmt printf-style format string.
 * @param ... Format arguments matching `fmt`.
 * @returns void.
 */
void dbgPrintf_P(PGM_P fmt, ...) {                                    // printf-style wrapper over dbgWrite()
    char buf[256];                                                      // stack buffer for the formatted line
    va_list ap;                                                          // variadic argument list
    va_start(ap, fmt);                                                  // begin reading args after `fmt`
    vsnprintf_P(buf, sizeof(buf), fmt, ap);                           // format from the flash format string, bounded to the buffer
    va_end(ap);                                                          // done reading variadic args
    dbgWrite(buf);                                                      // write the formatted line to both sinks
}

/**
 * Writes a raw buffer to Serial and Telnet.
 *
 * @param buf Null-terminated string to write; a null pointer is a silent no-op.
 * @returns void.
 */
void dbgWrite(const char *buf) {                                      // writes a raw buffer to Serial and Telnet
    if (!buf) return;                                                   // guard against a null buffer
    Serial.print(buf);                                                  // always mirror to Serial
    telnetWrite(buf);                                                  // also mirror to Telnet, if a client is connected
}



/** True if msg reads like a problem report, not routine state - used to
    pick ERR vs INF below (see logMsg()). */
/**
 * Checks whether a message reads like a problem report (vs routine state),
 * by scanning for a small set of case-insensitive keyword markers.
 *
 * @param msg Null-terminated message text to scan.
 * @returns True if any problem-indicating keyword was found; false otherwise.
 */
static bool looksLikeProblem(const char *msg) {                       // checks whether a message reads like a problem report (vs routine state), by scanning for a small set of case-insensitive keyword markers
    static const char *const markers[] = {                             // keywords that indicate an error/problem condition
        "error", "fail", "invalid", "bad ", "reject", "unsup", "lock", "no water", "timeout", "timed out" // compared ignoring case
    };

    for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) // check every marker keyword
        if (strcasestr(msg, markers[i])) return true;                 // case-insensitive match - this looks like a problem
    return false;                                                       // no marker matched - routine message
}

/** Line format: "[LEVEL] [TAG] message" - matches the SmartTV RMK
    firmware's termMsgLog() output ("[%s] [%s::%s] %s", level, ns, func,
    text - see AppLink.cpp) instead of this board's own older "tag # msg" /
    "tag ! msg" convention (itself a port of the ORIGINAL SmartTV
    firmware's PRNT::formatMSG style, now superseded on that side). tag
    plays the same role SmartTV's ns (module name) does; this board never
    tracked a separate per-function name the way SmartTV's __func__-driven
    DLOG_*() macros do, so that part of the bracket is simply omitted
    rather than faked. Level is still inferred from looksLikeProblem()
    (ERR vs INF) - callers weren't updated to pass one explicitly, so
    behaviour is otherwise unchanged, just re-skinned to read the same as
    the SmartTV's Serial/Telnet output now that both boards' Telnet
    sessions can reasonably be watched side by side. */
/**
 * Formats and writes one tagged, level-inferred log line to both sinks.
 *
 * @param tag Short module tag identifying the log line's source.
 * @param fmt printf-style format string for the message body.
 * @param ... Format arguments matching `fmt`.
 * @returns void.
 */
void logMsg_P(PGM_P tag, PGM_P fmt, ...) {                            // formats and writes one tagged, level-inferred log line to both sinks
    char buf[224];                                                      // stack buffer for the formatted message body
    va_list ap;                                                          // variadic argument list
    va_start(ap, fmt);                                                  // begin reading args after `fmt`
    vsnprintf_P(buf, sizeof(buf), fmt, ap);                           // format the message body from the flash format string
    va_end(ap);                                                          // done reading variadic args
    char tagRam[8];                                                   // RAM copy of the short module tag
    strncpy_P(tagRam, tag, sizeof(tagRam) - 1);                       // copy the tag out of flash
    tagRam[sizeof(tagRam) - 1] = '\0';                                // terminate even if the tag was cut
    dbgPrintf("[%s] [%s] %s\n", looksLikeProblem(buf) ? "ERR" : "INF", tagRam, buf); // add the inferred level and the tag, then write
}

/** Telnet terminals expect CRLF; translate LF -> CRLF so lines don't stack
    at the same column. Serial is unaffected. */
/**
 * Writes a buffer to the connected Telnet client, translating LF to CRLF.
 *
 * @param buf Null-terminated string to write; a null pointer or no connected client is a silent no-op.
 * @returns void.
 */
void telnetWrite(const char *buf) {                                   // writes a buffer to the connected Telnet client, translating LF to CRLF
    if (!buf) return;                                                   // guard against a null buffer
    if (!g_telnetCli || !g_telnetCli.connected()) return;             // no Telnet client currently connected - nothing to write to
    static char out[288];                                             // LF->CRLF copy of one line (callers format at most 256 bytes)
    size_t m = 0;                                                        // bytes used in `out`
    for (const char *p = buf; *p && m < sizeof(out) - 2; ++p) {       // walk the buffer one character at a time
        if (*p == '\n') out[m++] = '\r';                              // insert a CR before every LF, for proper terminal line breaks
        out[m++] = *p;                                                   // the character itself
    }
    // One write per line, and only if the socket can take it all right now:
    // per-byte write() with NoDelay made every char its own TCP segment, and on a
    // dead/slow client each call could block ~5 s, freezing loop() (UDP, buzzer,
    // OTA, everything). A dropped log line is far better than a stalled device.
    static unsigned long s_stallUntil = 0;                              // while in the future, the client is considered stalled - drop lines without waiting
    if ((long)(millis() - s_stallUntil) < 0) return;                  // recently stalled - don't spend any time on it
    unsigned long t0 = millis();                                        // bounded grace wait start (lets ACKs free buffer space during long dumps like "D")
    while ((size_t)g_telnetCli.availableForWrite() < m && millis() - t0 < 30) delay(1); // yields to the WiFi stack, at most 30 ms
    if ((size_t)g_telnetCli.availableForWrite() < m) {                // still no room - client isn't draining
        s_stallUntil = millis() + 2000UL;                              // stop trying for 2 s so a dead client costs ~nothing
        return;                                                         // drop this line instead of blocking
    }
    g_telnetCli.write((const uint8_t*)out, m);                          // single write, guaranteed to fit
}

/** Format ms as "Dd HHh MMm SSs" into a static buffer (not re-entrant - see
    cmdDebugInfo()'s two-separate-calls workaround). */
/**
 * Formats a millisecond duration as "Dd HHh MMm SSs".
 *
 * @param ms Duration in milliseconds.
 * @returns Pointer to an internal static buffer holding the formatted text (not re-entrant).
 */
const char* uptimeStr(unsigned long ms) {                             // formats a millisecond duration as "Dd HHh MMm SSs"
    return secondsStr(ms / 1000UL);                                   // same layout, from whole seconds
}

/**
 * Formats a duration in seconds as "Dd HHh MMm SSs". Takes seconds so long
 * totals cannot overflow the 49.7-day range of a millisecond value.
 *
 * @param s Duration in seconds.
 * @returns Pointer to an internal static buffer holding the formatted text (not re-entrant).
 */
const char* secondsStr(uint32_t s) {                                  // formats a duration in seconds as "Dd HHh MMm SSs". Takes seconds so long totals cannot overflow the 49.7-day range of a millisecond value
    static char buf[24];                                              // static output buffer (not re-entrant - see doc comment)
    unsigned long d = s / 86400UL;                                    // whole days
    unsigned long h = (s % 86400UL) / 3600UL;                        // remaining whole hours
    unsigned long m = (s % 3600UL)  / 60UL;                          // remaining whole minutes
    unsigned long r = s % 60UL;                                       // remaining whole seconds
    snprintf(buf, sizeof(buf), "%lud %02luh %02lum %02lus", d, h, m, r); // assemble the formatted duration string
    return buf;                                                         // hand back the static buffer
}

} // namespace LOG
