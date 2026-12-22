#pragma once                                                          // include this header only once per source file
/**
 * File:        Diag.h
 * Description: DIAG_HEALTH per-module diagnostic dumps - the old firmware's
 *              PRNT::_Debug(module) switch (22 categories, one exhaustive
 *              dump per module: wiring/config, EEPROM settings, live state,
 *              event logs) reborn on the new wire protocol. Debug.h's port
 *              notes explained why that switch wasn't carried over 1:1 (no
 *              opcode for it, and its one load-bearing case - a health
 *              summary - was already covered here as DIAG_CAT_HEALTH). This
 *              file is the other half of that decision reversed: once a
 *              real per-module category existed for HEALTH/NETWORK/LED/
 *              MOTION/TV/TASK/EEPROM, extending the same mechanism to the
 *              remaining 9 modules costs nothing new on the wire
 *              (DIAG_HEALTH's `category` field is already a free uint8_t)
 *              and restores the "debug everything, one module at a time"
 *              workflow the old firmware's Serial console gave for free.
 *
 *              Architecture (second pass, same day): each dump body now
 *              lives in its OWN module as a `Debug()` function -
 *              NET::Debug(), LED::Debug(), TV::Debug(), etc. - right next
 *              to that module's Setup()/Loop(), instead of one big file
 *              here that has to be kept in sync by hand whenever a
 *              module's State struct changes shape. This file (the
 *              "principal" debug entry point) only declares the Category
 *              enum and Dump() - a thin switch that calls the matching
 *              module's Debug(). See Diag.cpp for CAT_HEALTH's one-line
 *              summary, which stays here since it's genuinely cross-module
 *              (a line from each module, not owned by any single one).
 *
 *              Category id = DBG::Module (DebugConfig.h) + 1, so the same
 *              module ordering the app/HTA already use for SET_DEBUG_FLAGS
 *              covers this too - no second per-module id scheme to keep in
 *              sync. Category 0 stays the HEALTH one-line-per-module
 *              summary (unchanged from before this file existed).
 *
 *              Renumbered the old 7-entry DiagCategory (NETWORK=1, LED=2,
 *              MOTION=3, TV=4, TASK=5, EEPROM=6) to this new 15-module
 *              layout - both pickers this broke were updated to match in
 *              the same round of follow-up work: the Android app's
 *              SettingsManager.SET_Debug/SET_DebugSub/SET_DebugIcon (16
 *              entries, MainActivity's tabbed debug dialog groups 1-15 by
 *              the existing SET_DebugFlagGroup) and the HTA's data.js
 *              DIAG_CATEGORIES (derived from DBG_FLAG_MODULES, so its
 *              grouping can't drift from the app's either) plus ui.js's
 *              buildDiagCategories() drill-down panel.
 * Author:      FuzzBC
 * Date:        2026-09-05
 */
#include <Arduino.h>                                                    // core Arduino types

namespace DIAG {                                                        // DIAG_HEALTH per-module diagnostic dump subsystem namespace

// Category ids for the DIAG_HEALTH opcode's `category` field. 0 is the
// one-line-per-module health summary (Diag.cpp's own health()); 1-15 map
// directly to DBG::Module+1 (DebugConfig.h) and route to that module's own
// Debug() - a from-scratch exhaustive dump of that module's wiring/config
// constants, EEPROM-backed settings, live state, and (where one exists)
// its event-log ring buffer.
enum Category : uint8_t {                                              // DIAG_HEALTH sub-category ids
    CAT_HEALTH   = 0,                                                    // one-line summary, every module (unchanged - was DIAG_CAT_HEALTH)
    CAT_NET      = 1,                                                    // Net.cpp: WiFi + NTP/RTC
    CAT_LED      = 2,                                                    // Led.cpp: strip state, selection, pixel order, colours, ambient background
    CAT_TV       = 3,                                                    // Tv.cpp: power detection + on/off event log
    CAT_MOTION   = 4,                                                    // Motion.cpp: PIR detection + trigger log
    CAT_HB       = 5,                                                    // Hb.cpp: heartbeat idle-effect engine
    CAT_EE       = 6,                                                    // Eeprom.cpp: full settings table + dirty tracking
    CAT_UDPRAW   = 7,                                                    // Udpraw.cpp: ambilight stream receiver
    CAT_BME      = 8,                                                    // Bme.cpp: temperature/humidity sensor
    CAT_LISENS   = 9,                                                    // Lisens.cpp: ambient light sensor
    CAT_APP      = 10,                                                   // AppLink.cpp: phone-app link + ambient-mode toggle
    CAT_DIF      = 11,                                                   // DifLink.cpp: diffuser link
    CAT_MQTT     = 12,                                                   // Mqtt.cpp: HiveMQ transport
    CAT_MQTTCRED = 13,                                                   // MqttCred.cpp: provisioned broker credentials
    CAT_TELNET   = 14,                                                   // Telnet.cpp: debug console
    CAT_TASK     = 15,                                                   // Scheduler.cpp: cooperative task scheduler
    CAT_COUNT    = 16                                                    // sentinel - total number of categories
};

void Dump(uint8_t category);                                            // routes to the matching per-category dump, HEALTH on an unknown id

} // namespace DIAG
