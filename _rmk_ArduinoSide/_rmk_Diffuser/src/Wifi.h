#pragma once // include this header at most once per translation unit
// File: Wifi.h
// Description: WiFi connection sequencing and status LED. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's WIFI namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types

namespace WIFI {                                                      // WiFi and OTA module

void connectWiFi();                                                     // blocking WiFi connect with timeout during setup
void finishWifiConnect();                                               // start Telnet/UDP, trigger calibration on cold boot
void setupOTA();                                                        // configure and start ArduinoOTA with callbacks
void tickLed();                                                         // blink/solid status LED based on WiFi connection state
void tickWifi();                                                        // detect WiFi loss, restart connect
void tickWifiConnecting();                                              // poll non-blocking connect progress, finish when connected
void tickWifiSequence();                                                // step MODE button through calibration presses
bool wifiSequenceActive();                                              // report whether calibration sequence is in progress

} // namespace WIFI
