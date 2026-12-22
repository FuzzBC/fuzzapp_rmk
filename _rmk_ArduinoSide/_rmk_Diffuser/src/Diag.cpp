// File: Diag.cpp
// Description: Link A read-only diagnostics (DIAG_HEALTH / DIAG_PARFUM_TRACE
//              opcodes). Ported from _FuZzAPP_Diffuser.ino's DIAG namespace. The old '!'-
//              marker text-collision workaround is gone - the new protocol dispatches by
//              opcode, not by sniffing the first character of ASCII text, so the
//              collision it guarded against structurally can't happen anymore. Replies
//              go out as one or more LOG (0x03) telemetry frames instead of raw text.
// Author: FuzzBC
// Date: 2026-08-27
#include "Diag.h"                                                       // this module's own declarations
#include "Globals.h"                                                    // extern global diffuser/buzzer/usage state
#include "Log.h"                                                        // LOG::logMsg()
#include "ModeButton.h"                                                 // MODE::modeName()
#include "Usage.h"                                                      // REFILL_HISTORY_SIZE-related globals (via Globals.h)
#include "Parfum.h"                                                     // PARFUM::parfumRemainingMin()
#include "ProtoLink.h"                                                  // PROTOLINK::sendLog()
#include <stdarg.h>                                                     // va_list/va_start/va_end for printf-style formatting

namespace DIAG {                                                      // diagnostic reports module

static const uint8_t LOG_LEVEL_INFO = 2;                               // log level tag used for every diagnostic LOG telemetry frame

/** Format one diagnostic line and send it both ways: Serial/Telnet (tagged,
    via LOG::logMsg) and Link A (as a LOG telemetry frame to the requester -
    see PROTOLINK::sendLog()). */
/**
 * Formats one diagnostic line and sends it both to the Serial/Telnet debug
 * log and as a Link A LOG telemetry frame to the requester.
 *
 * @param fmt printf-style format string.
 * @param ... Format arguments matching `fmt`.
 * @returns void.
 */
static void diagLine_P(PGM_P fmt, ...) {                              // formats one diagnostic line and sends it both to the Serial/Telnet debug log and as a Link A LOG telemetry frame to the requester
    char buf[200];                                                      // stack buffer for the formatted line
    va_list ap;                                                          // variadic argument list
    va_start(ap, fmt);                                                  // begin reading args after `fmt`
    vsnprintf_P(buf, sizeof(buf), fmt, ap);                           // format from the flash format string, bounded to the buffer
    va_end(ap);                                                          // done reading variadic args
    LOG::logMsg("DIAG", "%s", buf);                                   // mirror the line to the Serial/Telnet debug log
    PROTOLINK::sendLog(LOG_LEVEL_INFO, buf);                          // also send it as a Link A LOG telemetry frame
}
#define diagLine(fmt, ...) diagLine_P(PSTR(fmt), ##__VA_ARGS__)       // keeps every diagnostic format string in flash

/** DIAG_HEALTH - one-shot health summary across every subsystem. */
/**
 * Handles the DIAG_HEALTH opcode: sends a one-shot subsystem health summary
 * covering WiFi, power, mode, heap, EEPROM, parfum, buzzer, and usage history.
 *
 * @returns void.
 */
void health() {                                                       // handles the DIAG_HEALTH opcode
    bool wifiOk = (WiFi.status() == WL_CONNECTED);                    // whether WiFi is currently connected
    bool heapOk = (ESP.getFreeHeap() >= 8000);                        // whether free heap is above the low-memory concern threshold
    unsigned long sinceSaveS = (millis() - g_usageLastSaveMs) / 1000UL; // seconds since the last EEPROM usage save

    diagLine("==== HEALTH SUMMARY ====");                             // section banner
    diagLine("WiFi     : %s (%d dBm)", wifiOk ? "OK" : "DOWN", (int)WiFi.RSSI()); // WiFi connection state and signal strength
    diagLine("Power    : %s%s", g_powered ? "ON" : "OFF", g_outOfWater ? " [OUT OF WATER]" : ""); // power state plus out-of-water flag
    diagLine("Mode     : %s", MODE::modeName(g_mode));               // current mode name
    diagLine("Free heap: %u B%s", (unsigned)ESP.getFreeHeap(), heapOk ? "" : " [LOW]"); // free heap, flagged if low
    diagLine("EEPROM   : last save %lus ago", sinceSaveS);           // time since the last EEPROM save
    diagLine("Parfum   : %s", g_parfumActive ? "ACTIVE" : "inactive"); // whether a parfum window is running
    diagLine("Buzzer   : env=%.1f active=%s burst=%u totalBeeps=%lu", // buzzer envelope-follower internal state
              g_buzEnv, g_buzToneActive ? "yes" : "no", g_buzBurst, g_buzTotalCount);
    diagLine("History  : %u/%u cycles, %lu lifetime refills", g_refillHistoryCount, REFILL_HISTORY_SIZE, g_totalRefillCount); // refill-history summary
    diagLine("==== %s ====", (wifiOk && heapOk) ? "ALL OK" : "ISSUES FOUND - see above"); // closing overall verdict banner
}

/** DIAG_PARFUM_TRACE - every Parfum-related field in one shot. */
/**
 * Handles the DIAG_PARFUM_TRACE opcode: sends a detailed trace of every
 * parfum-related state field.
 *
 * @returns void.
 */
void parfumTrace() {                                                  // handles the DIAG_PARFUM_TRACE opcode
    diagLine("==== PARFUM TRACE ====");                               // section banner
    diagLine("active     : %s", g_parfumActive ? "yes" : "no");      // whether a parfum window is currently active
    if (g_parfumActive) {                                              // only meaningful while a window is running
        diagLine("remaining  : %u of %u min set", PARFUM::parfumRemainingMin(), g_parfumSetMin); // remaining vs configured duration
    }
    const char *pendStr = (g_parfumPendingKind == PARFUM_PEND_ON)  ? "ON queued"  : // describe whatever command (if any) is queued behind the window
                          (g_parfumPendingKind == PARFUM_PEND_OFF) ? "OFF queued" : "none"; // or no command waiting
    diagLine("pending    : %s", pendStr);                             // report the queued-command state
    if (g_parfumHavePrevDn) {                                          // a prior mode was captured to potentially revert to
        diagLine("havePrevDn : yes (reverts to %s on natural expiry, if nothing queued)", MODE::modeName(g_parfumPrevMode)); // report the revert target
    } else {                                                             // no prior mode captured
        diagLine("havePrevDn : no (expiry shuts down if nothing queued)"); // report the shutdown-on-expiry fallback
    }
    diagLine("haveLastDn : %s (last mode %s)", g_haveLastDn ? "yes" : "no", MODE::modeName(g_lastDnMode)); // report the last-known turn-on payload state
}

} // namespace DIAG
