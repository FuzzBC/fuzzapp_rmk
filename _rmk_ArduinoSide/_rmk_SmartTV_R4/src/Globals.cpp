/**
 * File:        Globals.cpp
 * Description: Definitions for every module-level global declared
 *               `extern` in Globals.h - the NeoPixel strip objects, all
 *               per-module state singletons (LED/LISENS/HB/TV/MOTION/
 *               APP/DIF/TELNET/UDPRAW/BME/NET/MQTT/MQTTCRED), the WiFi/
 *               UDP/MQTT client objects, and the PROGMEM name tables.
 *               No functions - pure global state, defined once here so
 *               every other .cpp just extern-references it via Globals.h.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Globals.h"                                                 // this file's own declarations

uint32_t   TimeNow;                                                   // cached millis() snapshot, refreshed once per loop() iteration
bool       NET_Connected   = false;                                   // cached WiFi connectivity state (see NET::Connected_Cached())
uint32_t   NET_LastCheck   = 0;                                       // timestamp of the last NET_Connected cache refresh
__testmode TestMode     = _testmode_none;                             // currently-forced test mode, none by default
SCHED::TaskId TestMode_tID = SCHED::TASK_ID_NONE;                     // scheduler task id backing the active test mode's timeout

namespace LED { LEDx State; }                                         // LED subsystem's single state instance

Adafruit_NeoPixel stripFront(LED_START_I_UCOM + LED_UCOM_NUM, LED_PIN_FRONT, NEO_BRG + NEO_KHZ800); // front strip: TV ring + COM + UCOM
Adafruit_NeoPixel stripBack(LED_BED_NUM + LED_LAMP_NUM, LED_PIN_BACK, NEO_BRG + NEO_KHZ800); // back strip: BED + LAMP zones
Adafruit_NeoPixel stripHB(LED_HB_NUM, LED_PIN_HB, NEO_GRB + NEO_KHZ800); // dedicated HeartBeat strip, 178 physical pixels

const unsigned int LIGHT_SENS_LUX[3] = {42, 75, 125};                 // ADC threshold table separating the 4 lux brackets
const uint8_t LIGHT_SENS_RISE[3] = {0, 5, 5};                         // margin above each threshold before the level rises: up at 42 / 80 / 130
const uint8_t LIGHT_SENS_DROP[3] = {6, 10, 15};                       // margin below each threshold before the level drops: down at 36 / 65 / 110
const uint8_t LUX_BRIGHTNESS_OFFSET[4] = {0, 25, 50, 85};             // per-lux-level brightness offset, index 0 = darkest
namespace LISENS { LISENSx State; }                                   // light sensor subsystem's single state instance

namespace HB { HBx State; }                                           // HeartBeat effect engine's single scratch-state instance

namespace TV { TVx State; }                                           // TV on/off detection subsystem's single state instance

namespace MOTION { MOTIONx State; }                                   // motion detection subsystem's single state instance

namespace APP { ARDx Ard; }                                           // app-link liveness tracking (LastReceive/LastUdpReceive)
namespace APP { AMx Am; }                                             // ambient-mode toggle state
namespace APP { APPx State; }                                         // app-link state, starts all zero (APP::Setup() marks the selection cache stale)
WiFiUDP   APP_UDP;                                                     // UDP socket for the phone-app link
IPAddress APP_RECV_IP(0, 0, 0, 0);                                    // last sender IP seen on APP_UDP, learned per-packet

namespace DIF { DIFx State = {}; }                                    // diffuser link subsystem's single state instance
WiFiUDP   DIF_UDP;                                                     // UDP socket for the SmartTV<->Diffuser link
IPAddress DIF_TARGET_IP(192, 168, 1, 203);                            // fixed diffuser IP address on the local network

const char* const DIF_MODE_NAMES[DIF_MODE_MAX] PROGMEM = {           // diffuser dispense-mode display names, indexed 1..DIF_MODE_MAX
    "CONT", "10 SEC", "2H AFTER SLEEP", "4H AFTER SLEEP"              // modes 1-4
};
const char* const DIF_EFFECT_NAMES[DIF_EFFECT_COUNT + 1] PROGMEM = { // diffuser effect display names, indexed 0..DIF_EFFECT_COUNT
    "STATIC", "FADE", "PULSE", "RANDOM", "RAINBOW", "SPARKLE", "FIRE", "BOUNCE", "CONFETTI" // effects 0-8
};
const char* const DIF_STRIP_STATUS_NAMES[11] PROGMEM = {              // diffuser strip-status display names, indexed 0-10
    "OFF", "STATIC", "DUAL", "FADE", "PULSE", "RANDOM", "RAINBOW", "SPARKLE", "FIRE", "BOUNCE", "CONFETTI" // strip states 0-10
};

namespace TELNET { TELNETx State; }                                  // SmartTV's own Telnet console state instance
WiFiServer TELNET_Srv(TELNET_PORT);                                   // Telnet server socket, listening on TELNET_PORT
WiFiClient TELNET_Cli;                                                // the single connected Telnet client, if any

/* fps:                             15   25   30   60   90   120  150  200  240 */
const uint8_t LED_FPS_TABLE[LED_FPS_OPTIONS_TOTAL] PROGMEM = { 67,  40,  33,  17,  11,  8,   7,   5,   4  }; // per-tick delay (ms) for each selectable FPS option

namespace EE { EEx State; }                                           // EEPROM subsystem's single state instance
uint8_t EE_SET[EE_MEM_X];                                             // in-RAM mirror of every setting's current value
uint8_t EE_Changed[(EE_MEM_X + 7) / 8] = {0};                         // dirty bitmask, one bit per setting, pending EEPROM write
uint8_t EE_ColorChanged[(LED_NUM + 7) / 8] = {0};                    // dirty bitmask, one bit per LED, pending EEPROM colour write
uint8_t EE_AmbientChanged[(LED_NUM + 7) / 8] = {0};                  // dirty bitmask, one bit per LED, pending EEPROM ambient-colour write
bool    EE_UdpChanged    = false;                                    // true while the UDP-selection bitmask needs an EEPROM write
bool    EE_MotionChanged = false;                                    // true while motion-related settings need an EEPROM write

const int UDPRAW_BuffSize = LED_TV_NUM * 3;                           // exactly one ambilight frame: 3 bytes per TV pixel
uint8_t UDPRAW_Buffer[LED_TV_NUM * 3];                                // ambilight receive buffer, one frame
namespace UDPRAW { UDPRAWx State; }                                  // ambilight/UDPRAW stream subsystem's single state instance
WiFiUDP   UDPRAW_UDP;                                                  // UDP socket for the ambilight stream

namespace BME { BME280x State; }                                     // BME280 sensor subsystem's single state instance
BME280I2C bme280sensor;                                               // the BME280 sensor driver instance

// Same shared, gitignored _rmk_Shared/WiFiCredentials.h the Diffuser port
// already uses (see that port's Globals.h/DEF.h) - defines
// WIFI_SSID_VALUE/WIFI_PASS_VALUE, never committed. Included here (not via
// the sketch's DEF.h) since this is where the storage actually lives.
#include <WiFiCredentials.h>                                          // gitignored WiFi/MQTT credential value macros
const char WIFI_SSID[] PROGMEM = WIFI_SSID_VALUE;                    // WiFi SSID, stored in PROGMEM
const char WIFI_PASS[] PROGMEM = WIFI_PASS_VALUE;                    // WiFi password, stored in PROGMEM
const char MQTT_DEVICE_ID[] PROGMEM = MQTT_DEVICE_ID_VALUE;          // fixed per-deployment MQTT device id, stored in PROGMEM
namespace NET { NETx Wifi; }                                          // NET subsystem's WiFi-connect-timestamp state instance
namespace NET { DATEx Date; }                                         // NET subsystem's current-date/time state instance
WiFiUDP   RTC_UDP;                                                     // UDP socket used by the NTP client
NTPClient RTC_TimeClient(RTC_UDP);                                    // NTP client instance, bound to RTC_UDP
uint8_t   NET_WifiSt = netWifiOK;                                     // current WiFi connection status
uint8_t   RTC_Status = rtcOK;                                         // current NTP/RTC sync status

namespace MQTT { MQTTx State = {}; }                                  // MQTT transport subsystem's single state instance
WiFiSSLClient MQTT_Net;                                                // TLS-wrapped network client for the MQTT connection
PubSubClient  MQTT_Cli(MQTT_Net);                                     // MQTT client instance, bound to MQTT_Net
namespace MQTTCRED { MQTTCREDx State = {}; }                          // MQTT credential provisioning subsystem's single state instance
