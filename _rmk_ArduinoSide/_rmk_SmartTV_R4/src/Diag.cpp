/**
 * File:        Diag.cpp
 * Description: DIAG_HEALTH dispatcher - the "principal" debug entry
 *              point. Dump() just routes each category to that module's
 *              OWN Debug() (NET::Debug(), LED::Debug(), TV::Debug(), ...),
 *              the same way every module already owns its Setup()/Loop()
 *              rather than those living in one giant file. This file used
 *              to hold all 15 dump bodies itself (2026-09-05 first pass);
 *              moved out to each module the same day once the pattern
 *              proved out, so a module's debug output lives next to the
 *              state it's describing instead of in a parallel file that
 *              has to be kept in sync by hand.
 *
 *              CAT_HEALTH (category 0, the one-line-per-module summary)
 *              stays here rather than in any one module - it doesn't
 *              belong to a single module, it's this dispatcher's own
 *              cross-module overview, same as before.
 * Author:      FuzzBC
 * Date:        2026-09-05
 */
#include "Diag.h"                                                       // this module's own declarations
#include "Globals.h"                                                    // every module's extern State + config constants
#include "AppLink.h"                                                    // APP::termMsgLog, APP::getFreeRam, APP::Debug
#include "Net.h"                                                        // NET::Debug
#include "Led.h"                                                        // LED::Debug
#include "Tv.h"                                                         // TV::Debug
#include "Motion.h"                                                     // MOTION::Debug
#include "Hb.h"                                                         // HB::Debug
#include "Eeprom.h"                                                     // EE::Debug
#include "Udpraw.h"                                                     // UDPRAW::Debug
#include "Bme.h"                                                        // BME::Debug
#include "Lisens.h"                                                     // LISENS::Debug
#include "DifLink.h"                                                    // DIF::Debug
#include "Mqtt.h"                                                       // MQTT::Debug
#include "MqttCred.h"                                                   // MQTTCRED::Debug
#include "Telnet.h"                                                     // TELNET::Debug
#include "Scheduler.h"                                                  // SCHED::Debug

namespace DIAG {                                                        // DIAG_HEALTH per-module diagnostic dump subsystem namespace

/**
 * Logs a general health summary: uptime, WiFi, free RAM, LED/TV/diffuser
 * state, EEPROM save status. This dispatcher's own cross-module overview -
 * still the "open this first" one-liner set, unchanged since the original
 * single-category DIAG_HEALTH implementation.
 *
 * @returns void — logs the health summary as a side effect.
 */
static void health() {                                                // prints the overall health summary
    bool wifiOk = (WiFi.status() == WL_CONNECTED);                     // current WiFi connectivity
    bool ramOk  = (APP::getFreeRam() >= 4000);                          // whether free RAM is above the healthy floor
    unsigned long s = millis() / 1000UL;                                // uptime, seconds
    unsigned long d = s / 86400UL, h = (s % 86400UL) / 3600UL, m = (s % 3600UL) / 60UL, r = s % 60UL; // uptime broken into d/h/m/s
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "DIAG", "Health", "==== HEALTH SUMMARY ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "DIAG", "Health", "Uptime [%lud %02luh %02lum %02lus]", d, h, m, r); // uptime line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "DIAG", "Health", "WiFi [%s] (%d dBm)", wifiOk ? "OK" : "DOWN", (int)WiFi.RSSI()); // WiFi line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "DIAG", "Health", "RAM free [%d] of [%d] B%s", APP::getFreeRam(), ARD_RAM_TOTAL, ramOk ? "" : " [LOW]"); // RAM line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "DIAG", "Health", "LEDs [%s]", LED::State.Enabled ? "enabled" : "disabled"); // LED enabled line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TV,  "DIAG", "Health", "TV [%s]", TV::State.Status ? "on" : "off"); // TV line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_DIF, "DIAG", "Health", "Diffuser mode [%d] parfum [%d] min", DIF::State.Mode, DIF::State.ParfumMin); // diffuser line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE,  "DIAG", "Health", "EEPROM [%s]", (EE::State.tID != SCHED::TASK_ID_NONE) ? "save pending" : "up to date"); // EEPROM line
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "DIAG", "Health", "==== %s ====", (wifiOk && ramOk) ? "ALL OK" : "ISSUES FOUND"); // section footer
}

/**
 * Routes a DIAG_HEALTH category id to that module's own Debug(). Unknown
 * ids fall back to health(), same default-to-HEALTH behaviour as always.
 *
 * @param category One of the Category enum values (Diag.h).
 * @returns void — logs the matching category's diagnostics as a side effect.
 */
void Dump(uint8_t category) {                                         // prints the report of one category
    switch (category) {                                               // which report was asked for
        case CAT_NET:      NET::Debug();      break;                  // report of the WiFi and clock
        case CAT_LED:      LED::Debug();      break;                  // report of the LED strips
        case CAT_TV:       TV::Debug();       break;                  // report of the TV detection
        case CAT_MOTION:   MOTION::Debug();   break;                  // report of the motion sensors
        case CAT_HB:       HB::Debug();       break;                  // report of the HeartBeat strip
        case CAT_EE:       EE::Debug();       break;                  // report of the EEPROM
        case CAT_UDPRAW:   UDPRAW::Debug();   break;                  // report of the ambilight
        case CAT_BME:      BME::Debug();      break;                  // report of the climate sensor
        case CAT_LISENS:   LISENS::Debug();   break;                  // report of the light sensor
        case CAT_APP:      APP::Debug();      break;                  // report of the phone-app link
        case CAT_DIF:      DIF::Debug();      break;                  // report of the diffuser link
        case CAT_MQTT:     MQTT::Debug();     break;                  // report of the cloud link
        case CAT_MQTTCRED: MQTTCRED::Debug(); break;                  // report of the cloud login
        case CAT_TELNET:   TELNET::Debug();   break;                  // report of the Telnet console
        case CAT_TASK:     SCHED::Debug();    break;                  // report of the scheduler
        default:           health();          break;                  // overall summary for 0 and unknown categories
    }
}

} // namespace DIAG
