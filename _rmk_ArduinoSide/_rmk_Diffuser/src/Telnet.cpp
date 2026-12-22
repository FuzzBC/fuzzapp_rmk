// File: Telnet.cpp
// Description: console (Serial + Telnet, port 23). Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's TELNET namespace - this one is real and already
//              works, unlike the SmartTV's (see _rmk_docs/00_PLAN.md SS9 R1).
// Author: FuzzBC
// Date: 2026-08-27
#include "Telnet.h"                                                     // this module's own declarations
#include "Globals.h"                                                    // extern global mode/strip/telnet state
#include "Log.h"                                                        // LOG::logMsg()/dbgPrintf()/cmdHelp()/etc.
#include "ModeButton.h"                                                 // MODE::cmdModeTarget()/modeName()
#include "Strip.h"                                                      // STRIP::stripApplyEffectNext()/applyDnPayload()/etc.
#include "Parfum.h"                                                     // PARFUM::parfumStart()/parfumStop()
#include "ProtoLink.h"                                                  // PROTOLINK::cmdStatusQuery()
#include "Test.h"                                                       // TEST::runSelfTest() (DIF_TEST_MODE builds only)
#include "../_rmk_Diffuser_DEF.h"                                       // compile-time constants (MODE_MAX, PARFUM_MAX_MIN, ...)

namespace TELNET {                                                    // Telnet console module

/**
 * Parses a "PrefixNN" style numeric console command (e.g. "M3").
 *
 * @param s Trimmed, uppercased command string to parse.
 * @param prefix Expected leading character.
 * @param maxVal Maximum accepted numeric value.
 * @param out Output reference receiving the parsed value on success.
 * @returns True if `s` matched the prefix and a valid numeric value within range; false otherwise.
 */
static bool parseCmd(const char *s, char prefix, uint8_t maxVal, uint8_t &out) { // parses a "PrefixNN" style numeric console command
    if (s[0] != prefix || s[1] == '\0') return false;                 // must match the prefix and have at least one digit
    uint16_t v = 0;                                                     // accumulator for the parsed numeric value
    for (const char *p = s + 1; *p; p++) {                            // walk every character after the prefix
        const char c = *p;                                            // this character
        if (c < '0' || c > '9') return false;                        // not a digit - the command is malformed
        v = v * 10 + (c - '0');                                       // accumulate this digit into the running value
        if (v > maxVal) return false;                                 // value has already exceeded the allowed maximum
    }
    out = (uint8_t)v;                                                  // parsed successfully - hand back the value
    return true;                                                        // report success
}

/**
 * Parses and dispatches one console command line (Serial or Telnet).
 *
 * @param s Raw command line text (mutated in place: trimmed, CR stripped, uppercased).
 * @returns void.
 */
void handleCmd(const char *line) {                                    // parses and dispatches one console command line (Serial or Telnet)
    char s[CMD_LINE_MAX];                                             // normalized copy of the command
    while (isspace((unsigned char)*line)) line++;                     // skip leading blanks
    size_t len = 0;                                                   // characters kept so far
    for (; *line && len < sizeof(s) - 1; line++) s[len++] = (char)toupper((unsigned char)*line); // copy in upper case
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;      // drop trailing blanks and CR
    s[len] = '\0';                                                    // terminate the normalized command
    if (len == 0) return;                                             // blank line - nothing to dispatch
    uint8_t v = 0;                                                      // scratch value for parseCmd() output
    if      (parseCmd(s, 'M', MODE_MAX, v)) MODE::cmdModeTarget(v); // "M<n>" - drive to a specific mode
    else if (s[0] == 'P' && len >= 2) {                               // "P<n>" - parfum command
        char *end;                                                    // set to the first character that is not a digit
        const unsigned long mins = strtoul(s + 1, &end, 10);          // parsed minutes value
        const bool numeric = isdigit((unsigned char)s[1]) && *end == '\0'; // digits only, no sign or trailing text
        if (!numeric || mins > PARFUM_MAX_MIN) LOG::logMsg("CMD", "bad parfum minutes: [%s] (0-%d)", s, PARFUM_MAX_MIN); // reject malformed or out-of-range input
        else if (mins == 0) { if (g_parfumActive) PARFUM::parfumStop("console"); else vlogMsg("PARFUM", "already inactive"); } // "P0" cancels an active window, or no-ops if already inactive
        else                PARFUM::parfumStart((uint16_t)mins);     // start a parfum window for the requested duration
    }
    else if (!strcmp(s, "E")) { STRIP::stripApplyEffectNext(); LOG::logMsg("STRIP", "effect (manual)"); } // "E" cycles to the next animated strip effect
    else if (s[0] == 'C' && len == 7) {                               // "Crrggbb" - manual solid colour set
        unsigned int rgb = 0;                                          // parsed 24-bit RGB value
        char *end;                                                    // set to the first character that is not a hex digit
        rgb = strtoul(s + 1, &end, 16);                               // parse the 6 hex digits after 'C'
        if (*end == '\0' && isxdigit((unsigned char)s[1])) {          // all 6 were hex digits (sscanf accepted a partial match like "FFGGGG")
            DnPayload p{}; p.dual = false; p.effect = 0;              // build a single-colour, static (no-effect) payload
            p.brightness = 255; p.speedMs = STRIP_EFFECT_TICK_MS;   // full brightness, default effect speed (unused for static)
            p.r1 = (rgb >> 16) & 0xFF; p.g1 = (rgb >> 8) & 0xFF; p.b1 = rgb & 0xFF; // unpack the RGB channels from the hex value
            STRIP::applyDnPayload(p);                                 // apply the manual colour directly to the strip
        } else LOG::logMsg("CMD", "bad colour: [%s]", s);             // the hex value failed to parse
    }
    else if (!strcmp(s, "S")) { PROTOLINK::cmdStatusQuery(); LOG::cmdQuickStatus(); } // "S" - send a status reply and print a quick summary
    else if (!strcmp(s, "D")) LOG::cmdDebugInfo();                    // "D" - print the full debug info dump
    else if (!strcmp(s, "?") || !strcmp(s, "H")) LOG::cmdHelp();      // "?" or "H" - print the command help reference
#ifdef DIF_TEST_MODE                                                  // test build only
    else if (!strcmp(s, "T")) TEST::runSelfTest();                    // "T" - run the self-test sweep (test builds only)
#endif                                                                // end of the test-build part
    else LOG::logMsg("CMD", "unknown: [%s] - send ? or H for help", s); // anything else - report the unrecognized command
}

/**
 * Adds one received character to a console line buffer.
 *
 * @param b Line buffer to feed (one per input channel).
 * @param c Received character.
 * @returns True when c completed a line; b.text then holds it, terminated, and the buffer restarts with the next character.
 */
static bool feedLine(LineBuffer &b, char c) {                         // adds one received character to a console line buffer
    if (c == '\r') return false;                                      // ignore CR - only LF marks a complete line
    if (c == '\n') {                                                  // end of the line
        b.text[b.len] = '\0';                                         // terminate the collected text
        b.len = 0;                                                    // the next character starts a new line
        return true;                                                  // report a complete line
    }
    if (b.len < sizeof(b.text) - 1) b.text[b.len++] = c;              // keep the character, or drop it if the line is too long
    return false;                                                     // line not complete yet
}

/**
 * Collects Serial console characters without blocking and dispatches each
 * completed line. (Serial.readStringUntil() stalled loop() for up to 1 s on a
 * line without LF, long enough to miss a buzzer beep.)
 *
 * @returns void.
 */
void tickSerial() {                                                   // collects Serial console characters without blocking and dispatches each completed line
    static LineBuffer line;                                           // characters of the line being typed
    while (Serial.available())                                        // take only what the UART already received
        if (feedLine(line, (char)Serial.read())) handleCmd(line.text); // a full line arrived - run it
}

/**
 * Accepts a new Telnet client connection (dropping any existing one), and
 * reads/dispatches incoming command lines from the currently connected client.
 *
 * @returns void.
 */
void tickTelnet() {                                                   // accepts a new Telnet client connection (dropping any existing one), and reads/dispatches incoming command lines from the currently connected client
    if (g_telnetSrv.hasClient()) {                                    // a new client is waiting to be accepted
        WiFiClient nc = g_telnetSrv.accept();                        // accept the pending connection
        if (nc) {                                                        // the accept actually produced a valid client
            if (g_telnetCli && g_telnetCli.connected()) {            // a previous client is still connected
                LOG::logMsg("TELNET", "new client connecting - dropping previous one"); // announce the takeover
                g_telnetCli.stop();                                    // only one Telnet client is supported at a time - drop the old one
            }
            g_telnetCli = nc;                                          // adopt the new client as the current one
            g_telnetCli.setNoDelay(true);                             // disable Nagle's algorithm for responsive console output
            g_telnetBuf.len = 0;                                      // reset the incoming-line buffer for the fresh session
            LOG::dbgPrintf ("\n──────── %s TELNET ────────\n", OTA_HOSTNAME); // welcome banner naming this device
            LOG::dbgPrintf ("%-10s: %s\n", "IP", WiFi.localIP().toString().c_str()); // report this device's IP
            LOG::dbgPrintf ("%-10s: %s\n", "MAC", WiFi.macAddress().c_str()); // report this device's MAC address
            LOG::dbgPrintf ("%-10s: %d dBm\n", "Signal", (int)WiFi.RSSI()); // report the WiFi signal strength
            LOG::dbgPrintf ("%-10s: %s\n", "Uptime", LOG::uptimeStr(millis())); // report time since boot
            LOG::dbgPrintf ("%-10s: %s%s\n", "Mode", MODE::modeName(g_mode), // report the current mode, plus out-of-water flag
                       g_outOfWater ? "  [OUT OF WATER]" : "");
            LOG::dbgPrintf ("%-10s: %s\n", "Strip", STRIP::stripStatusName(STRIP::stripStatusCode())); // report the current strip status
            LOG::cmdHelp();                                            // print the command help reference for the new session
        }
    }

    if (!g_telnetCli || !g_telnetCli.connected()) {                  // no client is currently connected
        if (g_telnetCli) g_telnetCli.stop();                         // release any half-dead client object, just in case
        return;                                                         // nothing more to do without a connected client
    }
    while (g_telnetCli.available()) {                                 // drain every byte currently buffered from the client
        char c = g_telnetCli.read();                                  // read the next byte
        if (feedLine(g_telnetBuf, c)) {                               // a complete line has been received
            if (toupper((unsigned char)g_telnetBuf.text[0]) == 'Q' && g_telnetBuf.text[1] == '\0') { // "Q" closes this Telnet session
                LOG::telnetWrite("──────── session closed ────────\n"); // announce the closure to the client itself
                g_telnetCli.stop();                                   // close the connection
                LOG::logMsg("TELNET", "client quit (Q)");             // announce the quit to the debug log
                return;                                                 // stop processing - the client is gone
            }
            handleCmd(g_telnetBuf.text);                              // dispatch the completed line as a normal command
        }
    }
    if (!g_telnetCli.connected()) { g_telnetCli.stop(); LOG::logMsg("TELNET", "disconnected"); } // the client disconnected mid-read - clean up and announce it
}

} // namespace TELNET
