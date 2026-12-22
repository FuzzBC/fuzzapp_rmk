#pragma once                                                          // include this header only once per source file
/**
 * File: Net.h
 * Description: WiFi + NTP lifecycle: connect/reconnect, cached
 *              connectivity check, RTC sync/parse/resync. Ported 1:1 from
 *              _FuZzAPP_SmartTV_R4.ino's NET namespace (~420 lines).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <Arduino.h>                                                    // core Arduino types
#include <IPAddress.h>                                                  // IPAddress return type for getIP()
#include "Scheduler.h"                                                  // SCHED::TaskId for the periodic/retry tasks

namespace NET {                                                         // WiFi/NTP/RTC subsystem namespace

void Setup();                                                           // starts the WiFi connection attempt, begins the RTC
void Check(SCHED::TaskId taskId);                                       // periodic connectivity check, triggers Reconnect() as needed

void Connect();                                                         // (re)initiates the WiFi connection
bool Connected_Cached();                                                // returns the last-known connection state without a fresh check
IPAddress getIP();                                                      // returns the current local IP address
void SetModemWait(unsigned long ms);                                  // longest wait for one answer of the WiFi chip, see Net.cpp
bool IsConnected();                                                     // performs a fresh connectivity check
void Reconnect(SCHED::TaskId taskId);                                   // reconnect task - re-attempts the WiFi connection
int8_t RssiDbm();                                                       // current WiFi signal strength, dBm (clamped to int8_t range)

// Fixed per-deployment identity (MQTT_DEVICE_ID_VALUE, WiFiCredentials.h)
// for the MQTT topic path (see Globals.h's MQTT_TOPIC_* comment) - NOT
// derived from the WiFi MAC. That was tried first (auto-discovered by the
// app via TELEM_DEVICE_ID, sent on HELLO) but requires one local-WiFi
// connection to bootstrap before cloud mode works, which isn't always
// possible (e.g. away from the home network); a fixed, both-sides-know-it
// value has no bootstrap step at all. TELEM_DEVICE_ID is still sent (see
// AppLink.cpp) as a harmless no-op safety net in case the two ever drift.
const char* DeviceId();                                                 // returns this device's fixed MQTT identity string

void RTC_Begin();                                                       // starts the RTC and its NTP client
uint32_t RTC_EpochUTC();                                                // returns the current UTC epoch time
void RTC_Parse(SCHED::TaskId taskId);                                   // parses/validates a freshly-synced NTP time
void RTC_Resync(SCHED::TaskId taskId);                                  // periodic RTC resync task
void RTC_RetryTask(SCHED::TaskId taskId);                               // retry task for a failed RTC sync attempt
void setConnectTime(bool reset);                                        // records or clears the WiFi connection timestamp

void Debug();                                                           // DIAG_HEALTH CAT_NET - logs this module's full state, see Diag.cpp

} // namespace NET
