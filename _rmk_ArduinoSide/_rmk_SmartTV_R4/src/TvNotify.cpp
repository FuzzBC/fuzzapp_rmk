/**
 * File:        TvNotify.cpp
 * Description: Text banners on the Samsung TV ("HA Notify" app, HTTP).
 *              Sending is a small state machine: every Tick() does at most
 *              one step and all waiting is done with timestamps. The WiFi
 *              library itself can only wait for its chip, so one connection
 *              attempt still holds the loop, but never longer than
 *              MODEM_WAIT_MS per question to the chip. A TV that is on and
 *              answers takes milliseconds.
 * Author:      FuzzBC
 * Date:        2026-12-31
 */
#include "TvNotify.h"                                                // this file's own declarations
#include "Globals.h"                                                 // module states, TV_PIN, WiFiClient
#include "Net.h"                                                     // NET::Connected_Cached(), NET::SetModemWait()
#include "Ina.h"                                                     // supply voltage and current
#include "PowerTest.h"                                               // PWRTEST::Active()
#include "AppLink.h"                                                 // APP::termMsgLog
#include <stdio.h>                                                   // snprintf
#include <string.h>                                                  // strlen, memcmp
#include <math.h>                                                    // isnan, lroundf

namespace TVNOTIFY {                                                 // TV banner namespace

/* --- the TV --- */
static const char     TV_HOST[]        = "192.168.1.249";            // fixed address of the TV
static const uint16_t NOTIFY_PORT      = 8099;                       // HA Notify app
static const char     NOTIFY_PATH[]    = "/notify";                  // shows a banner
static const uint16_t START_PORT       = 8001;                       // Samsung's own service, starts apps
static const char     START_PATH[]     = "/api/v2/applications/HAnotifyPC.HANotify"; // starts the HA Notify app

/* --- times --- */
static const int      CONNECT_MS       = 250;                        // longest connection attempt
static const uint32_t MODEM_WAIT_MS    = 300;                        // longest wait for one answer of the WiFi chip; must be above CONNECT_MS
static const uint32_t REPLY_MS         = 2000;                       // longest wait for the HTTP answer
static const uint32_t POLL_MS          = 100;                        // pause between two looks for the answer
static const uint32_t APP_START_MS     = 4000;                       // time the TV app needs to start
static const uint32_t KEEP_MS          = 60000;                      // a banner that could not start by then is dropped

/* --- limits of the watched states, in tenths or in mV / mA --- */
static const int32_t  HUM_LOW   = 350,   HUM_HIGH  = 700,   HUM_BACK  = 20;  // 35 % and 70 %, normal again 2 % inside
static const int32_t  TEMP_LOW  = 180,   TEMP_HIGH = 250,   TEMP_BACK = 5;   // 18 C and 25 C, normal again 0.5 C inside
static const int32_t  VOLT_LOW  = 11000, VOLT_HIGH = 12500, VOLT_BACK = 200; // 11 V and 12.5 V, normal again 0.2 V inside
static const int32_t  AMP_LOW   = -32000, AMP_HIGH = 3000,  AMP_BACK  = 200; // 3 A, no lower limit, normal again 0.2 A inside
static const uint32_t CLIMATE_HOLD_MS  = 60000;                      // climate must stay outside this long
static const uint32_t OFFLINE_HOLD_MS  = 30000;                      // diffuser must be silent this long
static const uint32_t POWER_HOLD_MS    = 3000;                       // supply must stay outside this long
static const uint32_t AMBI_HOLD_MS     = 3000;                        // ambilight stream must run, or stay away, this long
static const uint32_t LUX_HOLD_MS      = 60000;                       // a new light level must stay this long
static const uint8_t  WATER_LEVELS[]   = { 15, 10, 5, 3, 1 };         // estimated water left, percent; one banner at each of them
static const uint32_t PERFUME_EARLY_MS = 15000;                      // an end this close to the planned time counts as finished, not as cancelled
static const uint32_t PERFUME_KEEP_MS  = 600000;                     // "perfume finished" is old news after 10 minutes
static const uint16_t SHOW_S           = 10;                         // how long these banners stay on the screen
static const uint16_t AMBI_SHOW_S      = 5;                           // ambilight and light level only tell something, so they leave sooner
static const uint8_t  TV_READY_COUNT   = 20;                         // seconds the TV must be on, its network needs a moment

/* --- texts used by the real banner and by its test --- */
static const char EMPTY_TEXT[]   = "Out of water. Please refill it."; // the diffuser is empty
static const char OFFLINE_TEXT[] = "Offline. It does not answer over WiFi."; // the diffuser is silent
static const char ONLINE_TEXT[]  = "Back online.";                    // it answers again
static const char WATER_TEXT[]   = "Water is low: about %ld %% left."; // one of WATER_LEVELS was reached
static const char PERFUME_TEXT[] = "Perfume mode has finished.";      // the timed run is over
static const char AMBI_ON_TEXT[]  = "Ambilight is on.";               // the stream is running
static const char AMBI_OFF_TEXT[] = "Ambilight is off.";              // the stream has ended

/* --- waiting banners --- */
static const uint8_t  SLOTS      = 2;                                // banners that can wait
static const size_t   BODY_SIZE  = 208;                              // longest finished JSON text with its terminator
static const size_t   TAIL_SIZE  = 20;                               // room kept for the end of the JSON text
static const size_t   TITLE_END  = 72;                               // the title is cut here, so the message keeps its room
static char     g_body[SLOTS][BODY_SIZE];                            // the JSON texts, slot 0 is the next one
static uint16_t g_show[SLOTS];                                       // seconds each one stays on the screen
static uint32_t g_added[SLOTS];                                      // when each one was stored
static uint8_t  g_count = 0;                                         // how many are waiting

/* --- sending --- */
enum Step : uint8_t { IDLE, REPLY, START, START_REPLY, APP_WAIT };   // what the next Tick() has to do
static WiFiClient g_client;                                          // the connection to the TV
static uint8_t  g_step    = IDLE;                                    // current step
static bool     g_retried = false;                                   // the TV app was already started for this banner
static uint32_t g_from    = 0;                                       // start of the current waiting time
static uint32_t g_polled  = 0;                                       // last look for an answer
static uint32_t g_pause   = 0;                                       // pause after the last banner, so that it can be read

/* --- watching --- */
typedef struct Watch {                                               // memory of one watched state
    int8_t   zone;                                                   // accepted state: 0 = normal, -1 = too low, 1 = too high or fault
    int8_t   next;                                                   // state seen now, accepted after its hold time
    bool     due;                                                    // the banner for this state is still to be stored
    uint32_t since;                                                  // when "next" was seen first
} Watch;                                                             // type of one watched state
static Watch   g_water, g_offline, g_hum, g_temp, g_volt, g_amp, g_ambi, g_lux; // one per event, all start as normal
static uint8_t g_levels = 0;                                         // how many of WATER_LEVELS were announced since the last refill
static bool     g_welcome = false;                                   // the TV was seen off, greet when it is on again
static uint16_t g_perfume = 0;                                       // last remaining perfume minutes, 0 = not running
static uint32_t g_perfumeEnd  = 0;                                   // when the perfume time should be over
static uint32_t g_perfumeDone = 0;                                   // when it was over
static bool     g_perfumeDue  = false;                               // its banner is still to be stored
static uint8_t g_tvOn = 0;                                           // counts the seconds the TV is on, up to TV_READY_COUNT

/* --- test on request --- */
static uint8_t     g_testPos   = 0;                                   // place of the test banner in the queue, 0 = none is waiting
static bool        g_testShown = false;                               // the last test was shown
static const char *g_testWhy   = "no test since the start";           // how it ended
static int         g_testCode  = 0;                                   // HTTP status, 0 if there is none

/**
 * Appends text to a JSON string. Quotes, backslashes and line breaks are
 * escaped, other control characters become a space. A text that is too long
 * is cut between two characters, never inside one.
 *
 * @param dst Buffer.
 * @param pos Write position.
 * @param end First position that must stay free.
 * @param src Text (UTF-8), NULL counts as empty.
 * @returns The new write position.
 */
static size_t addEscaped(char *dst, size_t pos, size_t end, const char *src) { // appends text to a JSON string
    if (src == NULL) return pos;                                      // nothing to add
    while (*src) {                                                    // every character
        const uint8_t c = (uint8_t)*src;                              // its first byte
        char esc = 0;                                                 // letter behind the backslash, 0 = none
        if (c == '"' || c == '\\') esc = (char)c;                     // these two escape as themselves
        else if (c == '\n') esc = 'n';                                // line feed
        else if (c == '\r') esc = 'r';                                // carriage return
        else if (c == '\t') esc = 't';                                // tab
        if (esc) {                                                    // needs a backslash
            if (pos + 2 > end) break;                                 // no room for both
            dst[pos++] = '\\';                                        // the backslash
            dst[pos++] = esc;                                         // and its letter
            src++;                                                    // next character
            continue;                                                 // done with this one
        }
        size_t len = 1;                                               // bytes of this character
        while (((uint8_t)src[len] & 0xC0) == 0x80) len++;             // a UTF-8 character may have more of them
        if (pos + len > end) break;                                   // does not fit any more
        for (size_t i = 0; i < len; i++) dst[pos++] = (c < 0x20) ? ' ' : src[i]; // copy it, control characters as a space
        src += len;                                                   // next character
    }
    return pos;                                                       // where the next text goes
}

/**
 * Asks the TV for a connection. Holds the loop for CONNECT_MS at most when
 * nobody answers.
 *
 * @param port TCP port on the TV.
 * @returns True when connected.
 */
static bool open(uint16_t port) {                                     // connects to the TV
    g_client.setConnectionTimeout(CONNECT_MS);                        // the library default would wait far longer
    if (g_client.connect(TV_HOST, port)) return true;                 // connected
    g_client.stop();                                                  // give the socket back
    return false;                                                     // no connection
}

/**
 * Sends one HTTP POST over the open connection.
 *
 * @param port Port, for the Host line.
 * @param path Path on the TV.
 * @param body JSON text, may be empty.
 * @returns True when the WiFi chip accepted all of it.
 */
static bool post(uint16_t port, const char *path, const char *body) { // sends one HTTP POST
    char head[192];                                                   // request line and headers
    const size_t bodyLen = strlen(body);                              // size of the JSON text
    const int n = snprintf(head, sizeof(head), "POST %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
        path, TV_HOST, (unsigned)port, (unsigned)bodyLen);            // build the headers
    if (n <= 0 || (size_t)n >= sizeof(head)) return false;            // did not fit
    if (g_client.write((const uint8_t *)head, (size_t)n) != (size_t)n) return false; // send the headers
    return bodyLen == 0 || g_client.write((const uint8_t *)body, bodyLen) == bodyLen; // send the text
}

/**
 * Looks for the HTTP answer without waiting for it.
 *
 * @param now Current TimeNow snapshot.
 * @returns The HTTP status, 0 = nothing yet, -1 = no valid answer in time.
 */
static int reply(uint32_t now) {                                      // looks for the HTTP answer
    if ((uint32_t)(now - g_polled) < POLL_MS) return 0;               // looked a moment ago
    g_polled = now;                                                   // remember this look
    char line[13] = "";                                               // "HTTP/1.1 200" and its terminator
    if (g_client.available() < 12) return ((uint32_t)(now - g_from) >= REPLY_MS) ? -1 : 0; // not there yet
    if (g_client.read((uint8_t *)line, 12) != 12) return -1;          // could not be read
    if (memcmp(line, "HTTP/1.", 7) != 0) return -1;                   // not an HTTP answer
    return atoi(line + 9);                                            // the status number
}

/**
 * Ends the current banner, sent or not, and makes room for the next one.
 *
 * @param now   Current TimeNow snapshot.
 * @param shown True when the TV accepted it.
 * @param why   Short reason for the log.
 * @param code  HTTP status, 0 if there is none.
 * @returns void.
 */
static void finish(uint32_t now, bool shown, const char *why, int code) { // ends the current banner
    APP::termMsgLog(shown ? APP_LOG_INF : APP_LOG_WRN, APP_SRC_SYS, "TVNOTIFY", __func__, "banner %s: %s [%d]", shown ? "shown" : "NOT shown", why, code); // log the result
    g_pause = shown ? g_show[0] * 1000UL : 0;                         // leave it on the screen before the next one
    if (g_testPos > 0 && --g_testPos == 0) { g_testShown = shown; g_testWhy = why; g_testCode = code; } // it was the test, keep the result for Test(0)
    for (uint8_t i = 1; i < g_count; i++) {                           // move the others up
        memcpy(g_body[i - 1], g_body[i], BODY_SIZE);                  // text
        g_show[i - 1]  = g_show[i];                                   // duration
        g_added[i - 1] = g_added[i];                                  // age
    }
    g_count--;                                                        // one less
    g_retried = false;                                                // the next one has its own second try
    g_from = now;                                                     // the pause starts now
    g_step = IDLE;                                                    // ready
}

/**
 * Tries to hand the first waiting banner to the TV app.
 *
 * @param now Current TimeNow snapshot.
 * @returns void.
 */
static void send(uint32_t now) {                                      // hands the banner to the TV app
    if (!open(NOTIFY_PORT)) {                                         // the app does not answer
        if (g_retried) finish(now, false, "app does not answer", 0);  // this was the second try
        else g_step = START;                                          // start the app in the next pass
        return;                                                       // nothing sent
    }
    if (!post(NOTIFY_PORT, NOTIFY_PATH, g_body[0])) {                 // the connection broke
        g_client.stop();                                              // close it
        finish(now, false, "sending failed", 0);                      // not repeated, it may have arrived
        return;                                                       // done
    }
    g_from = g_polled = now;                                          // the answer has REPLY_MS from now on
    g_step = REPLY;                                                   // wait for it
}

/**
 * Does the next step of the current banner, if one is due.
 *
 * @param now Current TimeNow snapshot.
 * @returns void.
 */
static void sendStep(uint32_t now) {                                  // does the next sending step
    int code;                                                         // HTTP status
    switch (g_step) {                                                 // where are we?
        case IDLE:                                                    // a banner is waiting
            if ((uint32_t)(now - g_from) < g_pause) return;           // the last one is still on the screen
            g_pause = 0;                                              // the pause is over
            if (!NET::Connected_Cached() || (LED::State.Enabled && TV::State.Transitioning)) { // no WiFi, or a TV on/off effect that must not stutter
                if ((int32_t)(now - g_added[0]) > (int32_t)(KEEP_MS + g_show[0] * 1000UL)) finish(now, false, "waited too long", 0); // old news
                return;                                               // try again in the next pass
            }
            send(now);                                                // first try
            return;                                                   // one step per pass

        case REPLY:                                                   // the banner was sent
            code = reply(now);                                        // is the answer there?
            if (code == 0) return;                                    // not yet
            g_client.stop();                                          // close the connection
            finish(now, code == 200, code < 0 ? "no answer" : "HTTP status", code < 0 ? 0 : code); // 200 = shown
            return;                                                   // done

        case START:                                                   // the app is not running
            g_retried = true;                                         // only once per banner
            if (!open(START_PORT)) { finish(now, false, "TV does not answer", 0); return; } // the TV is off
            if (!post(START_PORT, START_PATH, "")) { g_client.stop(); finish(now, false, "app start failed", 0); return; } // the connection broke
            g_from = g_polled = now;                                  // the answer has REPLY_MS from now on
            g_step = START_REPLY;                                     // wait for it
            return;                                                   // one step per pass

        case START_REPLY:                                             // the start was requested
            code = reply(now);                                        // is the answer there?
            if (code == 0) return;                                    // not yet
            g_client.stop();                                          // close the connection
            if (code != 200) APP::termMsgLog(APP_LOG_WRN, APP_SRC_SYS, "TVNOTIFY", __func__, "app start answered [%d]", code); // the second try will show if it runs
            g_from = now;                                             // the app starts now
            g_step = APP_WAIT;                                        // give it time
            return;                                                   // one step per pass

        case APP_WAIT:                                                // the app is starting
            if ((uint32_t)(now - g_from) >= APP_START_MS) send(now);  // second and last try
            return;                                                   // done for this pass
    }
}

/**
 * Compares a value with its limits. Once outside, it must come back by
 * "back" before it counts as normal, so a value that hovers around a limit
 * sends one banner and not many.
 *
 * @param v    Value.
 * @param low  Below this is too low.
 * @param high Above this is too high.
 * @param back Distance to come back.
 * @param was  The state accepted so far.
 * @returns -1 too low, 0 normal, 1 too high.
 */
static int8_t zoneOf(int32_t v, int32_t low, int32_t high, int32_t back, int8_t was) { // compares a value with its limits
    if (v < low  || (was < 0 && v < low + back))  return -1;          // too low, or not far enough back
    if (v > high || (was > 0 && v > high - back)) return 1;           // too high, or not far enough back
    return 0;                                                         // normal
}

/**
 * Accepts a new state after its hold time. A return to normal is worth a
 * banner only if the problem was shown before.
 *
 * @param w    The watched state.
 * @param seen State seen now.
 * @param hold Time it must last, ms.
 * @param now  Current TimeNow snapshot.
 * @returns True while a banner for the accepted state is still to be sent;
 *          zone 0 then means "back to normal".
 */
static bool changed(Watch &w, int8_t seen, uint32_t hold, uint32_t now) { // accepts a new state after its hold time
    if (seen != w.next) { w.next = seen; w.since = now; }             // something new, start its time
    if (w.next != w.zone && (uint32_t)(now - w.since) >= hold) {      // it lasted long enough
        w.due  = (w.next != 0) || !w.due;                             // a problem always, normal only if the problem was shown
        w.zone = w.next;                                              // accept it
    }
    return w.due && g_tvOn >= TV_READY_COUNT;                         // hold the banner back while the TV is off
}

/**
 * Stores the banner for a value outside its limits, or back inside.
 *
 * @param w     The watched state.
 * @param title Title.
 * @param low   Text in front of a value that is too low.
 * @param high  Text in front of a value that is too high.
 * @param v     Value in tenths.
 * @param min   Lower limit in tenths.
 * @param max   Upper limit in tenths.
 * @param unit  Unit.
 * @returns void.
 */
static void tell(Watch &w, const char *title, const char *low, const char *high, int32_t v, int32_t min, int32_t max, const char *unit) { // stores the banner for a value
    char text[80];                                                    // the message
    const int32_t a = v < 0 ? -v : v;                                 // the sign is written separately
    if (w.zone == 0) snprintf(text, sizeof(text), "OK again: %s%ld.%ld %s", v < 0 ? "-" : "", (long)(a / 10), (long)(a % 10), unit); // back to normal
    else snprintf(text, sizeof(text), "%s: %s%ld.%ld %s (limit %ld %s)", w.zone < 0 ? low : high, v < 0 ? "-" : "", (long)(a / 10), (long)(a % 10), unit, (long)((w.zone < 0 ? min : max) / 10), unit); // too low or too high
    w.due = !tvNotify(title, text, SHOW_S);                           // if there is no room, the next look tries again
}

/**
 * Stores the banner for the room's light level, drawn as three dots in
 * the title.
 *
 * @param message Text under the dots.
 * @param level   Level, 1 (dark) to 4.
 * @returns False when there was no room.
 */
static bool tellLux(const char *message, uint8_t level) {             // stores the light level banner
    char title[16] = "LUX";                                           // the three dots follow
    for (uint8_t i = 1; i < 4; i++) strcat(title, i < level ? " \xE2\x97\x8F" : " \xE2\x97\x8B"); // a full or an empty dot; level 1 has no full one
    return tvNotify(title, message, AMBI_SHOW_S);                     // say so
}

/**
 * Stores the banner for the supply voltage.
 *
 * @param w     The watched state.
 * @param title Title.
 * @param mv    Voltage, mV.
 * @returns void.
 */
static void tellVolt(Watch &w, const char *title, int32_t mv) {       // stores the voltage banner
    char text[64];                                                    // the message
    if (w.zone == 0) snprintf(text, sizeof(text), "Voltage OK again: %ld.%02ld V", (long)(mv / 1000), (long)(mv % 1000 / 10)); // back to normal
    else snprintf(text, sizeof(text), "Voltage too %s: %ld.%02ld V (limit %s V)", w.zone < 0 ? "low" : "high", (long)(mv / 1000), (long)(mv % 1000 / 10), w.zone < 0 ? "11" : "12.5"); // build it
    w.due = !tvNotify(title, text, SHOW_S);                           // if there is no room, the next look tries again
}

/**
 * Stores the banner for the supply current.
 *
 * @param w     The watched state.
 * @param title Title.
 * @param ma    Current, mA.
 * @returns void.
 */
static void tellAmp(Watch &w, const char *title, int32_t ma) {        // stores the current banner
    char text[64];                                                    // the message
    if (w.zone == 0) snprintf(text, sizeof(text), "Current OK again"); // back to normal
    else snprintf(text, sizeof(text), "Current too high: %ld.%02ld A (limit 3 A)", (long)(ma / 1000), (long)(ma % 1000 / 10)); // build it
    w.due = !tvNotify(title, text, SHOW_S);                           // if there is no room, the next look tries again
}

/**
 * Announces the falling water level of the diffuser, once at each of
 * WATER_LEVELS. The level is not measured: it is the usage since the last
 * refill compared with the average of the earlier fillings, the same number
 * the app shows. If several levels were passed while the TV was off, only
 * the present one is announced.
 *
 * @returns void.
 */
static void waterLevel() {                                            // announces the falling water level
    if (DIF::State.Mode == DIF_MODE_NO_RESPONSE || DIF::State.Mode == DIF_MODE_OUT_OF_WATER) return; // unknown, or empty, which has its own banner
    int32_t pct = 100;                                                // no estimate before the first complete filling
    if (DIF::State.UsageRefillCount > 0 && DIF::State.UsageAvgMin > 0) pct = 100 - (int32_t)DIF::State.UsageAccumMin * 100 / DIF::State.UsageAvgMin; // same formula as in the app
    if (pct < 0) pct = 0;                                             // this filling lasts longer than the average
    uint8_t passed = 0;                                               // levels reached now
    while (passed < sizeof(WATER_LEVELS) && pct <= WATER_LEVELS[passed]) passed++; // count them
    if (passed < g_levels) g_levels = passed;                         // refilled, all of them count again
    if (passed == g_levels || g_tvOn < TV_READY_COUNT) return;        // nothing new, or nobody can see it
    char text[64];                                                    // the message
    snprintf(text, sizeof(text), WATER_TEXT, (long)pct);                   // build it
    if (tvNotify("Diffuser", text, SHOW_S)) g_levels = passed;        // if there is no room, the next look tries again
}

/**
 * Builds the welcome text. Values that are not known are left out.
 *
 * @param text Buffer.
 * @param size Its size.
 * @returns Length of the text, 0 when nothing is known.
 */
static size_t welcomeText(char *text, size_t size) {                  // builds the welcome text
    text[0] = 0;                                                      // empty so far
    size_t n = 0;                                                     // its length
    if (!isnan(BME::State.Temperature)) {                             // a real temperature
        const int32_t v = lroundf(BME::State.Temperature * 10.0f), a = v < 0 ? -v : v; // in tenths, sign separate
        n += snprintf(text + n, size - n, "Room: %s%ld.%ld \xC2\xB0" "C. ", v < 0 ? "-" : "", (long)(a / 10), (long)(a % 10)); // add it
    }
    if (!isnan(BME::State.Humidity)) n += snprintf(text + n, size - n, "Humidity: %ld %%.", lroundf(BME::State.Humidity)); // a real humidity
    return n;                                                         // how much there is
}

/**
 * Greets with the room temperature and the humidity once the TV
 * has been turned on. A restart of the board while the TV is on does not
 * greet.
 *
 * @returns void.
 */
static void welcome() {                                               // greets when the TV was turned on
    static uint8_t off = 0;                                           // seconds the TV is off, up to 5
    if (g_tvOn != 0) off = 0;                                         // it is on, or was a moment ago
    else if (off < 5) off++;                                          // count the seconds
    else g_welcome = true;                                            // really off, greet next time
    if (!g_welcome || g_tvOn < TV_READY_COUNT) return;                // nothing to do yet

    char text[80];                                                    // the message
    const size_t n = welcomeText(text, sizeof(text));                 // the climate
    if (n == 0 || tvNotify("Welcome", text, SHOW_S)) g_welcome = false; // done; if there is no room, the next look tries again
}

/**
 * Notices the end of the diffuser's perfume mode. The diffuser only reports
 * the remaining minutes, so the planned end is worked out from them: an end
 * near it is "finished", an earlier one was cancelled and stays quiet, and
 * so does an end because the water ran out.
 *
 * @param now Current TimeNow snapshot.
 * @returns void.
 */
static void perfume(uint32_t now) {                                   // notices the end of the perfume mode
    if (DIF::State.Mode != DIF_MODE_NO_RESPONSE) {                    // while it is silent its minutes are not real
        const uint16_t left = DIF::State.ParfumMin;                   // remaining minutes, rounded up
        if (left > 0 && left != g_perfume) g_perfumeEnd = now + left * 60000UL; // started or one minute less, this is most exact
        if (left > 0) g_perfumeDue = false;                           // running again, the last end does not matter any more
        else if (g_perfume > 0 && DIF::State.Mode != DIF_MODE_OUT_OF_WATER && (int32_t)(now - (g_perfumeEnd - PERFUME_EARLY_MS)) >= 0) { // it ended on time
            g_perfumeDue  = true;                                     // tell it
            g_perfumeDone = now;                                      // but not much later
        }
        g_perfume = left;                                             // remember for the next look
    }
    if (g_perfumeDue && (uint32_t)(now - g_perfumeDone) > PERFUME_KEEP_MS) g_perfumeDue = false; // the TV was off too long
    if (g_perfumeDue && g_tvOn >= TV_READY_COUNT && tvNotify("Diffuser", PERFUME_TEXT, SHOW_S)) g_perfumeDue = false; // say so once
}

/**
 * Looks at every watched state once per second and stores a banner when one
 * has changed to a problem.
 *
 * @param now Current TimeNow snapshot.
 * @returns void.
 */
static void watch(uint32_t now) {                                     // looks at the watched states
    static uint32_t last = 0;                                         // time of the last look
    if ((uint32_t)(now - last) < 1000) return;                        // once per second is enough
    last = now;                                                       // remember this one

    // The pin is read here and not taken from TV::State, which stands still
    // while the lights are switched off in the app. Same limit as TV::Status().
    if (analogRead(TV_PIN) / TV_ADC_DIVIDER < 15) { if (g_tvOn < TV_READY_COUNT) g_tvOn++; } // the TV is on
    else g_tvOn = (g_tvOn > 5) ? g_tvOn - 5 : 0;                      // off; a single wrong reading does not count much

    welcome();                                                        // comes before the banners that waited for the TV
    perfume(now);                                                     // end of the perfume mode

    // Diffuser. While it is silent nobody knows its water, so that stays as it was.
    const bool silent = DIF::State.Mode == DIF_MODE_NO_RESPONSE;      // it does not answer
    const int8_t water = silent ? g_water.zone : (DIF::State.Mode == DIF_MODE_OUT_OF_WATER ? 1 : 0); // 1 = empty
    if (changed(g_water, water, 0, now)) g_water.due = g_water.zone != 0 && !tvNotify("Diffuser", EMPTY_TEXT, SHOW_S); // the diffuser has already checked twice; no "OK again", it may only be trying once more
    const int8_t offline = NET::Connected_Cached() ? (silent ? 1 : 0) : g_offline.zone; // without our own WiFi we cannot tell
    if (changed(g_offline, offline, OFFLINE_HOLD_MS, now)) g_offline.due = !tvNotify("Diffuser", g_offline.zone ? OFFLINE_TEXT : ONLINE_TEXT, SHOW_S); // silent, or back, for long enough

    waterLevel();                                                     // 15, 10, 5, 3 and 1 percent left

    // Ambilight. When the stream ends because the TV went off, nobody needs to read that later.
    if (changed(g_ambi, UDPRAW::State.Status ? 1 : 0, AMBI_HOLD_MS, now)) g_ambi.due = !tvNotify("Ambilight", g_ambi.zone ? AMBI_ON_TEXT : AMBI_OFF_TEXT, AMBI_SHOW_S); // started or ended
    if (g_ambi.zone == 0 && g_tvOn < TV_READY_COUNT) g_ambi.due = false; // the TV is off, forget the end

    // Light level. The first one after a start is no change, and changes while the TV is off are not told later.
    const bool first = g_lux.zone == 0;                               // no level accepted yet
    const bool tellIt = changed(g_lux, (int8_t)LISENS::State.Lux, LUX_HOLD_MS, now); // a new one stayed long enough
    if (first || g_tvOn < TV_READY_COUNT) g_lux.due = false;          // nothing to tell
    else if (tellIt) g_lux.due = !tellLux("Room Light", (uint8_t)g_lux.zone); // show the new level

    // Climate. A missing sensor reads NaN and changes nothing.
    const float hum = BME::State.Humidity, temp = BME::State.Temperature; // last readings
    if (!isnan(hum)) {                                                // a real humidity
        const int32_t v = lroundf(hum * 10.0f);                       // in tenths, as it is shown
        if (changed(g_hum, zoneOf(v, HUM_LOW, HUM_HIGH, HUM_BACK, g_hum.zone), CLIMATE_HOLD_MS, now)) // outside for long enough
            tell(g_hum, "Humidity", "Air too dry", "Air too humid", v, HUM_LOW, HUM_HIGH, "%"); // say so
    }
    if (!isnan(temp)) {                                               // a real temperature
        const int32_t v = lroundf(temp * 10.0f);                      // in tenths, as it is shown
        if (changed(g_temp, zoneOf(v, TEMP_LOW, TEMP_HIGH, TEMP_BACK, g_temp.zone), CLIMATE_HOLD_MS, now)) // outside for long enough
            tell(g_temp, "Room temperature", "Too cold", "Too warm", v, TEMP_LOW, TEMP_HIGH, "\xC2\xB0" "C"); // say so
    }

    // Supply. No sensor is not a problem, and the stability test loads it on purpose.
    if (INA::State.Status == INA::NO_SENSOR || PWRTEST::Active()) return; // nothing to judge
    const int32_t mv = INA::State.MilliVolts, ma = INA::State.MilliAmps; // last reading
    if (changed(g_volt, zoneOf(mv, VOLT_LOW, VOLT_HIGH, VOLT_BACK, g_volt.zone), POWER_HOLD_MS, now)) tellVolt(g_volt, "Power supply", mv); // outside, or back, for long enough
    if (changed(g_amp, zoneOf(ma, AMP_LOW, AMP_HIGH, AMP_BACK, g_amp.zone), POWER_HOLD_MS, now)) tellAmp(g_amp, "Power supply", ma); // outside, or back, for long enough
}

/**
 * Handles SET_TEST_NOTIFY. Stores one of the real banners, with "(test)"
 * in the title, and lets it take the normal way to the TV. The watched
 * states are not touched and the TV is not checked first, so a test with
 * the TV off shows the real error. Problem banners use example values.
 *
 * @param kind 1-23 = banner, 0 = how did the last test end.
 * @returns For a banner: OK stored, BLOCKED no room, REJECTED unknown kind.
 *          For 0: OK shown, REJECTED not shown, BLOCKED still on its way;
 *          the reason is sent as a log line first.
 */
Proto::AckResult Test(uint8_t kind) {                                 // sends a banner on request
    if (kind == 0) {                                                  // how did it end
        if (g_testPos > 0) return Proto::AckResult::BLOCKED;          // not finished yet
        APP::termMsgLog(g_testShown ? APP_LOG_INF : APP_LOG_WRN, APP_SRC_TEST, "TVNOTIFY", __func__, "banner %s: %s [%d]", g_testShown ? "shown" : "NOT shown", g_testWhy, g_testCode); // the reason in words
        return g_testShown ? Proto::AckResult::OK : Proto::AckResult::REJECTED; // and the result
    }
    if (kind > 23) return Proto::AckResult::REJECTED;                 // unknown banner
    if (g_count >= SLOTS) return Proto::AckResult::BLOCKED;           // two are already waiting

    static const char DIFFUSER[] = "Diffuser (test)", HUM[] = "Humidity (test)", TEMP[] = "Room temperature (test)", POWER[] = "Power supply (test)"; // titles
    char text[80];                                                    // message of the banners that need one built
    Watch w = {};                                                     // a state of its own for the shared functions
    if (kind == 7 || kind == 10 || kind == 13) w.zone = -1;           // too low
    if (kind == 8 || kind == 11 || kind == 14 || kind == 16) w.zone = 1; // too high
    switch (kind) {                                                   // which banner
        case 1:  if (welcomeText(text, sizeof(text)) == 0) strcpy(text, "Nothing is known yet."); tvNotify("Welcome (test)", text, SHOW_S); break; // with the real climate
        case 2:  snprintf(text, sizeof(text), WATER_TEXT, (long)WATER_LEVELS[0]); tvNotify(DIFFUSER, text, SHOW_S); break; // water is low
        case 3:  tvNotify(DIFFUSER, EMPTY_TEXT, SHOW_S); break;       // out of water
        case 4:  tvNotify(DIFFUSER, OFFLINE_TEXT, SHOW_S); break;     // offline
        case 5:  tvNotify(DIFFUSER, ONLINE_TEXT, SHOW_S); break;      // back online
        case 6:  tvNotify(DIFFUSER, PERFUME_TEXT, SHOW_S); break;     // perfume mode finished
        case 7: case 8: case 9:                                       // humidity: dry, humid, normal again
            tell(w, HUM, "Air too dry", "Air too humid", w.zone < 0 ? HUM_LOW - 10 : w.zone > 0 ? HUM_HIGH + 10 : 450, HUM_LOW, HUM_HIGH, "%"); break; // 1 % outside, or 45 %
        case 10: case 11: case 12:                                    // temperature: cold, warm, normal again
            tell(w, TEMP, "Too cold", "Too warm", w.zone < 0 ? TEMP_LOW - 5 : w.zone > 0 ? TEMP_HIGH + 5 : 215, TEMP_LOW, TEMP_HIGH, "\xC2\xB0" "C"); break; // 0.5 degrees outside, or 21.5
        case 13: case 14: case 15:                                    // voltage: low, high, normal again
            tellVolt(w, POWER, w.zone < 0 ? VOLT_LOW - 200 : w.zone > 0 ? VOLT_HIGH + 200 : 12000); break; // 0.2 V outside, or 12 V
        case 18: tvNotify("Ambilight (test)", AMBI_ON_TEXT, AMBI_SHOW_S); break; // ambilight on
        case 19: tvNotify("Ambilight (test)", AMBI_OFF_TEXT, AMBI_SHOW_S); break; // ambilight off
        case 20: case 21: case 22: case 23: tellLux("Room Light (test)", kind - 19); break; // light level 1 to 4
        default:                                                      // 16, 17: current high, normal again
            tellAmp(w, POWER, AMP_HIGH + 200); break;                 // 0.2 A outside; "OK again" shows no value
    }
    g_testPos = g_count;                                              // it is the last one in the queue
    return Proto::AckResult::OK;                                      // on its way
}

/**
 * Watches the states and sends the waiting banners, one small step per call.
 *
 * @param now Current TimeNow snapshot.
 * @returns void.
 */
void Tick(uint32_t now) {                                             // call every loop()
    watch(now);                                                       // may store a banner
    if (g_count == 0) return;                                         // nothing to send
    NET::SetModemWait(MODEM_WAIT_MS);                                 // a failed connection costs the full limit, so keep it short
    sendStep(now);                                                    // one step
    NET::SetModemWait(NET_MODEM_WAIT_MS);                             // back to the normal limit
}

} // namespace TVNOTIFY

/**
 * Shows a banner on the TV. Returns at once, TVNOTIFY::Tick() sends it. Call
 * it when a state changes, not on every loop() pass.
 *
 * @param title   Title, long ones are cut.
 * @param message Text, long ones are cut.
 * @param seconds How long it stays on the screen.
 * @returns False when two banners are already waiting and this one was not stored.
 */
bool tvNotify(const char *title, const char *message, uint16_t seconds) { // shows a banner on the TV
    using namespace TVNOTIFY;                                         // the queue lives there
    if (g_count >= SLOTS) return false;                               // no room
    char *b = g_body[g_count];                                        // the free slot
    size_t n = snprintf(b, BODY_SIZE, "{\"title\":\"");               // start of the JSON text
    n = addEscaped(b, n, TITLE_END, title);                           // the title
    n += snprintf(b + n, BODY_SIZE - n, "\",\"message\":\"");         // between the two
    n = addEscaped(b, n, BODY_SIZE - TAIL_SIZE, message);             // the message
    snprintf(b + n, BODY_SIZE - n, "\",\"timeout\":%u}", (unsigned)seconds); // the duration and the end
    g_show[g_count]  = seconds;                                       // remember it for the pause afterwards
    g_added[g_count] = millis();                                      // and when it was stored
    g_count++;                                                        // one more is waiting
    return true;                                                      // stored
}
