/**
 * File:        Debug.cpp
 * Description: Serial + Telnet debug output layer. Owns the native-USB
 *              Serial liveness ping/pong protocol (this hardware's
 *              (bool)Serial alone can lie about whether anything is
 *              actually listening), the guarded Serial print path, and
 *              the printf-style log() helper every DLOG_x()/DLOGV_x()
 *              macro ultimately calls.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Debug.h"                                                   // this file's own declarations
#include "Telnet.h"                                                  // TELNET::Mirror()
#include "Globals.h"                                                 // shared board state
#include <stdio.h>                                                   // vsnprintf
#include <stdarg.h>                                                  // va_list/va_start/va_end
#include <string.h>                                                  // strlen

namespace Debug {                                                    // Serial + Telnet debug output namespace

static uint32_t s_lastPingMs = 0;                                    // timestamp of the last liveness ping sent
static uint32_t s_lastPongMs = 0;                                    // timestamp of the last liveness pong received
static bool s_wasSerialUp = false;                                   // last-seen (bool)Serial state, for edge detection

/**
 * Sends the liveness ping on LIVENESS_PING_MS while (bool)Serial is true,
 * and drains any incoming bytes looking for the pong. A fresh false->true
 * edge gets an optimistic grace period (lastPongMs stamped "now", an
 * immediate ping queued) so output isn't held back before the first
 * ping-pong round trip completes. Call once per .ino loop() iteration.
 *
 * @returns void — services the Serial liveness ping/pong protocol as a side effect.
 */
void SerialLivenessLoop() {                                          // services the Serial liveness ping/pong protocol
    bool isUp = (bool)Serial;                                         // current raw Serial-present state
    if (isUp && !s_wasSerialUp) {                                     // fresh false->true edge
        s_lastPongMs = millis();                                       // optimistic grace - assume alive right away
        s_lastPingMs = 0;                                              // force an immediate ping this tick
    }
    s_wasSerialUp = isUp;                                              // remember this tick's state for the next edge check
    if (!isUp) return;                                                 // nothing to do while Serial is down

    uint32_t now = millis();                                           // current timestamp
    if ((uint32_t)(now - s_lastPingMs) >= LIVENESS_PING_MS) {          // due for another ping
        Serial.write((uint8_t)LIVENESS_PING_BYTE);                     // send the ping byte
        s_lastPingMs = now;                                             // record this ping's timestamp
    }
    while (Serial.available() > 0) {                                   // drain every waiting byte
        if (Serial.read() == LIVENESS_PONG_BYTE) s_lastPongMs = now;   // a pong arrived - refresh the liveness timestamp
    }
}

/**
 * True while (bool)Serial AND the last pong is within LIVENESS_TIMEOUT_MS
 * - see Globals.h's comment on why (bool)Serial alone isn't trusted.
 *
 * @returns true if Serial is present and a pong was received recently.
 */
bool SerialLive() {                                                  // reports whether Serial is genuinely live (present + ponging)
    if (!(bool)Serial) return false;                                  // Serial not even present
    return (uint32_t)(millis() - s_lastPongMs) < LIVENESS_TIMEOUT_MS; // true only if a pong arrived recently enough
}

/**
 * Writes one line to Serial only while SerialLive() - this board's Serial
 * is native USB (TinyUSB), and writing with nothing enumerated/reading
 * can block. Same guard the original firmware used for its Serial output
 * on this same hardware, which is why it's safe for termMsgLog()
 * (AppLink.cpp) to mirror every INF-and-above call here unconditionally
 * instead of only the 2 boot-banner lines this module started with.
 *
 * @param line The line to write (no newline appended).
 * @returns void — writes to Serial as a side effect, if live.
 */
void printSerial(const char *line) {                                // writes one line to Serial only while genuinely live
    if (SerialLive()) Serial.print(line);                             // guarded write - avoids blocking on an unread native-USB port
}

/**
 * printSerial() + mirrors to the Telnet client (no-op there while
 * disabled/unconnected - see Telnet.cpp). Does not append a newline -
 * callers pass one if they want one, same as the original PRNT::_print().
 *
 * @param line The line to write/mirror (no newline appended).
 * @returns void — writes to Serial and mirrors to Telnet as a side effect.
 */
void print(const char *line) {                                      // writes to Serial and mirrors to the Telnet client
    printSerial(line);                                                 // guarded Serial write
    TELNET::Mirror(line);                                              // mirror to Telnet (no-op if disabled/unconnected)
}

/**
 * printf-style helper, newline-terminated. Truncates silently past 160
 * chars - every real call site in this codebase is well under that.
 *
 * @param format printf-style format string.
 * @param ...    Format arguments.
 * @returns void — formats and prints the line as a side effect.
 */
void log(const char *format, ...) {                                 // printf-style, newline-terminated log helper
    char buf[160];                                                     // fixed-size format buffer
    va_list args;                                                       // variadic argument list
    va_start(args, format);                                            // begin reading the variadic arguments
    vsnprintf(buf, sizeof(buf), format, args);                         // format into the buffer, silently truncated if too long
    va_end(args);                                                      // done reading the variadic arguments

    size_t len = strlen(buf);                                         // length actually written
    if (len > sizeof(buf) - 2) len = sizeof(buf) - 2;                 // a cut line gives up its last character for the newline
    buf[len] = '\n';                                                  // always end the line
    buf[len + 1] = '\0';                                              // and terminate it
    print(buf);                                                        // write + mirror the finished line
}

} // namespace Debug
