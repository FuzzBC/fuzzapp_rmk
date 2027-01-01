#pragma once                                                          // include-once guard
/**
 * File:        Globals.h
 * Description: State structs + extern declarations for every module-
 *              level variable, mirroring _FuZzAPP_SmartTV_R4_DEF.h's
 *              struct/extern section and the .ino's GLOBALS block. All
 *              defined once in Globals.cpp. No functions - macros,
 *              enums, structs, and extern declarations only.
 *
 *              Removed vs the original: TASKx/HBx (the shared
 *              step-state singleton) - replaced by SCHED::Scratch, one
 *              private slot per task (see Scheduler.h). Removed:
 *              taskId_t (TaskJockeyMod's type) - replaced by
 *              SCHED::TaskId.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include <Arduino.h>                                                  // core Arduino types/functions
#include <Adafruit_NeoPixel.h>                                        // NeoPixel strip driver
#include <WiFiS3.h>                                                    // WiFi stack for this board
#include <WiFiUdp.h>                                                   // UDP socket support
#include <NTPClient.h>                                                 // NTP time sync client
#include <PubSubClient.h>                                              // MQTT client library
#include <Wire.h>                                                      // I2C bus, for the BME280 sensor
#include <BME280I2C.h>                                                 // BME280 temperature/humidity sensor driver
#include <TimeLib.h>                                                   // hour()/minute()/second()/day()/month()/year() helpers
#include "Scheduler.h"                                                // SCHED::TaskId/Scratch types
#include "Led.h"   // CRGB/CHSV                                       // color struct types
#include "DebugConfig.h"   // DLOG_*()/DLOGV_*() per-module runtime debug macros // runtime debug/verbose logging macros
#include "Profile.h"       // PROFILE::Arm()/Record()/Tick() - opt-in per-phase loop timing recorder // optional loop-phase timing profiler

/* --- GLOBAL MACROS --- */
#define NL              "\n"                                          // newline literal, for building formatted strings
#define FW_NAME          "FuZzAPP SmartTV R4 (rmk)"                  // firmware display name
#define SERIAL_BAUD     115200                                        // Serial port baud rate
#define TIMEFIELD(t, f) (t[f] < 10 ? "0" : ""), t[f]                  // zero-pads a time array field for printf-style formatting
#define TIMEVAL(v)      ((v) < 10 ? "0" : ""), (v)                    // zero-pads a raw value for printf-style formatting
#define S_TO_MS(x)      ((uint32_t)(x) * 1000UL)                      // converts seconds to milliseconds

#define BIT_SET(arr, bit)   ((arr)[(bit) / 8] |= (1 << ((bit) % 8)))  // sets one bit in a packed bitmask array
#define BIT_CLEAR(arr, bit) ((arr)[(bit) / 8] &= ~(1 << ((bit) % 8))) // clears one bit in a packed bitmask array
#define BIT_TEST(arr, bit)  (((arr)[(bit) / 8] & (1 << ((bit) % 8))) != 0) // tests one bit in a packed bitmask array
#define BIT_CLEAR_ALL(arr, size) memset((arr), 0, (size))            // clears every bit in a packed bitmask array
// memset(arr, true, size) is NOT equivalent to BIT_SET_ALL - true/1 as a
// fill byte only sets bit 0 of every byte (0x01), not all 8 bits. Confirmed
// live in production as the root cause of colour changes silently not
// persisting for ~7 of every 8 LEDs - see 02_REGRESSION.md.
#define BIT_SET_ALL(arr, size)   memset((arr), 0xFF, (size))         // sets every bit in a packed bitmask array (0xFF, not 0x01)

/* --- LED zone layout (see _rmk_docs/02_REGRESSION.md A.5 for the ASCII diagram) --- */
#define LED_PIN_FRONT   10                                             // data pin for the front strip (TV+COM+UCOM)
#define LED_PIN_BACK    11                                             // data pin for the back strip (BED+LAMP)
#define LED_PIN_HB       7                                             // data pin for the dedicated HeartBeat strip
#define LED_TV_NUM      30                                             // number of physical LEDs in the TV ring
#define LED_COM_NUM     10                                             // number of physical LEDs in the COM zone
#define LED_UCOM_NUM     2                                             // number of physical LEDs in the UCOM (dual-color context) zone
#define LED_BED_NUM      8                                             // number of physical LEDs in the BED zone
#define LED_LAMP_NUM    10                                             // number of physical LEDs in the LAMP zone
#define LED_HB_NUM     178                                             // number of physical LEDs on the HeartBeat strip
// HB's physical center is NOT at LED_HB_NUM/2 - the strip is wired with an
// uneven pixel count on each side of true center (81 left / 97 right).
// Every motion-on effect that treats HB as a symmetric center-out/edge-in
// zone must pivot on this constant, not on LED_HB_NUM>>1, or its visual
// center sits ~8 pixels off the real middle.
#define LED_HB_LEFT_NUM  81                                            // HB pixel count from the true physical center to the left end
#define LED_HB_RIGHT_NUM (LED_HB_NUM - LED_HB_LEFT_NUM)                // HB pixel count from the true physical center to the right end (97)
#define LED_START_I_TV    0                                            // TV zone's starting logical index
#define LED_START_I_COM   (LED_START_I_TV   + LED_TV_NUM)              // COM zone's starting logical index
#define LED_START_I_UCOM  (LED_START_I_COM  + LED_COM_NUM)             // UCOM zone's starting logical index
#define LED_START_I_BED   (LED_START_I_UCOM + LED_UCOM_NUM)            // BED zone's starting logical index
#define LED_START_I_LAMP  (LED_START_I_BED  + LED_BED_NUM)             // LAMP zone's starting logical index
#define LED_START_I_HB    (LED_START_I_LAMP + LED_LAMP_NUM)            // HB zone's starting logical index
#define LED_HB_NUM_FAKE   1                                            // HB is collapsed to 1 fake logical slot in the wire protocol
#define LED_NUM           (LED_START_I_HB + LED_HB_NUM_FAKE)           // total logical LED count (real zones + 1 fake HB slot)
#define LED_NUM_TOTAL     (LED_START_I_HB + LED_HB_NUM)                // total physical LED count (real zones + all 178 real HB pixels)
// Single shared brightness ceiling for both the main TV strip and HB -
// used to be two separate values (120 / 100); merged into one so the
// dial, the gamma curve, and every cap in Led.cpp agree on one number.
#define LED_BRIGHTNESS_MAX  100                                        // shared brightness ceiling for every zone including HB
// Maximum brightness per part, settings EE_HB_MAX, EE_TV_MAX and EE_DIF_MAX.
// Output is scaled so that brightness 100 becomes this LED level (0-255), so
// they, not the ceiling above, decide the highest current. HeartBeat starts lower because that strip hangs on the
// 5 V converter, which sagged to 4.4 V with the whole strip white at 100.
#define LED_HB_MAX_DEFAULT   80                                        // HeartBeat strip
#define LED_TV_MAX_DEFAULT  100                                        // 12 V strips: TV, COM, UCOM, BED and LAMP
#define DIF_MAX_DEFAULT     255                                        // diffuser strip, 255 = the full strip; stored in the diffuser, our setting mirrors it
#define LED_MAX_LOWEST       20                                        // lowest value accepted for these settings
#define LED_REFRESH_TIME   1000                                        // periodic full-strip refresh interval, ms
#define LED_FPS_OPTIONS_TOTAL   9                                      // number of selectable FPS presets
#define LED_FPS_DEFAULT_INDEX   5                                      // default FPS preset index
extern const uint8_t LED_FPS_TABLE[LED_FPS_OPTIONS_TOTAL] PROGMEM;    // per-tick delay (ms) for each FPS preset, defined in Globals.cpp

/* --- LIGHT SENSOR --- */
#define LIGHT_SENSOR_PIN          A1                                  // analog pin the light sensor is wired to
#define LIGHT_SENSOR_CHECK_TIME   2000                                 // total sampling window duration, ms
#define LIGHT_SENSOR_SAMPLES      200                                  // number of ADC samples averaged per window
// getLuxBrightness()'s per-lux-level brightness offset (see
// LUX_BRIGHTNESS_OFFSET[] below) - used to be a single app-adjustable
// ceiling (EE_OTHER_BRIGHTNESS_AUTO, id 13, "BRIGHTNESS LUX INCREASE") fed
// through a linear ramp from Lux level 1; now fixed, independently-tuned
// per level instead.

/* --- TV --- */
#define TV_PIN              17                                         // analog pin the TV sense circuit is wired to
#define TV_ADC_DIVIDER      15                                         // divides the raw ADC reading down to a usable scale
#define TV_TEST_PIN_ON       0                                         // simulated pin value while test mode forces TV ON
#define TV_TEST_PIN_OFF     30                                         // simulated pin value while test mode forces TV OFF
#define TV_DEBOUNCE_TIME    70                                         // minimum stable-reading duration before acting, ms
#define TV_READ_STATUS_TIME 1000                                       // throttle interval between debounced status evaluations, ms
#define TV_LOG_INDEX_MAX    30                                         // number of entries kept in the TV on/off event log

/* --- MOTION --- */
#define MOTION_PIN_COM          4                                      // digital pin for the COM-zone motion sensor
#define MOTION_PIN_BED          8                                      // digital pin for the BED-zone motion sensor
#define MOTION_CHECK_TIME    2000                                      // periodic motion-check interval, ms
#define MOTION_TIME_FIX       300                                      // debounce margin applied to motion sensor readings, ms
#define MOTION_LOG_INDEX_MAX    5                                      // number of entries kept in the motion trigger log
#define MOTION_COLLISION_BLOOM_MAX_TICKS 150                          // cap on ticks a collision-bloom animation may run

/* --- NET --- */
#define NET_CHECK_TIME      30UL                                       // periodic WiFi health-check interval, seconds
#define NET_CONNECT_TIMEOUT 10UL                                       // max time to wait for an initial WiFi connect, seconds
#define NET_RETRY_DELAY     30UL                                      // delay between two WiFi.begin() attempts, seconds
#define NET_RETRY_POLL       3UL                                      // how often a running attempt is checked, seconds
#define NET_BEGIN_WAIT_MS  100UL                                      // longest WiFi.begin() may block, ms
#define NET_MODEM_WAIT_MS 1000UL                                      // longest wait for one answer of the WiFi chip while running, ms (library default: 10000)
#define NET_SEND_WAIT_MS   100UL                                      // the same limit while sending one UDP packet to the app, ms
#define NET_SEND_LIMIT_MS  500UL                                      // longest time spent on repeating one failed UDP packet, ms
#define NET_RTC_RETRY       10UL                                       // delay before retrying a failed NTP sync, seconds
#define NET_RTC_RESYNC   21600UL                                       // periodic forced NTP resync interval, seconds (6h)
#define NET_IP_TIMEOUT      10UL                                       // max time to wait for a DHCP-assigned IP, seconds
#define NET_TIMEZONE             2                                    // winter (standard) offset from UTC, hours; Net.cpp adds 1 h in EU summer time
#define NET_CHECK_INTERVAL     500                                     // minimum interval between cached-connectivity refreshes, ms

// WiFi connecting effect on the COM LEDs, see WifiFx.cpp
#define WIFIFX_BRIGHTNESS     60                                      // effect brightness before the room-light correction, 0-APP_BRIGHT
#define WIFIFX_FRAME_MS     30UL                                      // time between two frames, ms
#define WIFIFX_FILL_MS    1300UL                                      // time the light needs from the centre to both ends, ms
#define WIFIFX_CYCLE_MS   1500UL                                      // one fill plus its fade-out, ms
#define WIFIFX_BLINK_ON_MS 350UL                                      // lit part of one green blink, ms
#define WIFIFX_BLINK_MS    600UL                                      // one green blink with its pause, ms
#define WIFIFX_BLINKS        2UL                                      // number of green blinks once connected
#define WIFIFX_DEBOUNCE_MS 1500UL                                     // a lost link must stay down this long before the effect starts, ms
#define WIFIFX_BOOT_MIN_MS 3000UL                                     // shortest time the blue effect shows at power-on, ms (two cycles)
#define _HH  0                                                          // hour field index into a 6-element time array
#define _MI  1                                                          // minute field index into a 6-element time array
#define _SS  2                                                          // second field index into a 6-element time array
#define _DD  3                                                          // day field index into a 6-element time array
#define _MM  4                                                          // month field index into a 6-element time array
#define _YY  5                                                          // year field index into a 6-element time array (offset from 2000)

/* --- UDPRAW --- */
#define UDPRAW_CHECK_TIME       5000                                   // max silence before an active ambilight stream is torn down, ms
#define UDPRAW_LED_MOVIE_DELAY  6000                                   // delay before the non-TV fade-in ramp starts after Init(), ms

/* --- APP (Link B) --- */
#define APP_BRIGHT              LED_BRIGHTNESS_MAX                     // app-facing brightness ceiling, shared with the main LED cap
#define APP_UDP_PORT            8472                                   // UDP port for the phone-app link
#define APP_UDP_MAX_BUFFER_SIZE 256                                    // max buffer size for one app-link UDP packet, bytes
#define APP_UDP_TIMEOUT         100                                    // per-attempt UDP send timeout, ms
#define APP_TRANSPORT_UDP        0                                     // transport id: local UDP
#define APP_TRANSPORT_MQTT       1                                     // transport id: MQTT cloud
#define APP_ACK_DEDUP_MS      3000   /* re-ack (don't re-run) a repeated seq within this window */ // dedup window for a resent command seq, ms
#define POWER_REPEAT_MS   10000                                       // an unchanged supply reading is sent again after this long, ms
#define KeepAlive_MS      10000                                       // app-link keep-alive ping interval, ms
#define APP_ALIVE_TIMEOUT_MS  30000   /* aligned with LIVENESS_TIMEOUT_MS below - same 30s ceiling across app/Telnet/Serial */ // app-link liveness timeout, ms
#define APP_FAULT_WIFI        0x0001                                   // fault bit: WiFi unstable
#define APP_FAULT_NTP         0x0002                                   // fault bit: NTP sync failed
#define APP_FAULT_EEPROM      0x0004                                   // fault bit: EEPROM write did not verify
#define APP_FAULT_BME         0x0008                                   // fault bit: climate sensor unavailable
#define APP_FAULT_DIF_NORESP  0x0010                                   // fault bit: diffuser not responding
#define APP_FAULT_DIF_NOWATER 0x0020                                   // fault bit: diffuser out of water
#define APP_FAULT_EEPROM_BOOT 0x0040   /* schema/CRC mismatch found on boot - RAM defaulted to zero, see Eeprom.cpp Read() */ // fault bit: EEPROM reset on boot
#define APP_FAULT_MQTT        0x0080   /* broker unreachable after backing off (see Mqtt.cpp MQTT_BACKOFF_STREAK), WiFi otherwise up */ // fault bit: MQTT broker unreachable
#define APP_WATCHDOG_MS       1500                                     // app-link watchdog interval, ms
#define PROFILE_WINDOW_MS          60000       /* Profile.h/.cpp - loop-phase execution-time recording window, armed by UDPRAW/motion/TV-on/app-message */ // profiler recording window duration, ms
#define DEBUG_FLAGS_CHECK_MS       5000        /* how often T_DebugFlagsWatchdog re-checks the runtime debug flags (DebugConfig.h) */ // debug-flags watchdog check interval, ms
#define DEBUG_FLAGS_MAX_ON_MS      (10UL*60UL*1000UL)  /* hard ceiling - any flag left on this long auto-clears regardless of who's connected */ // hard ceiling before a debug flag auto-clears, ms

/* --- Serial/Telnet liveness ping-pong (Debug.cpp / Telnet.cpp) ---
   (bool)Serial and WiFiClient::connected() alone can't tell "someone's
   actually reading" from "cable's plugged in" / "socket hasn't noticed
   the peer is gone yet" (both live-tested false positives this session).
   A silent 1-byte ping, replied to by whatever's on the other end (the
   FuZzAPP_FlashConsole Compiler app auto-replies - see its network.py),
   gives a real signal: no reply within LIVENESS_TIMEOUT_MS and the
   channel is treated as not actually there, same "don't send data at
   nowhere" reasoning as APP_ALIVE_TIMEOUT_MS below. A raw terminal
   (Serial Monitor, plain PuTTY) won't auto-reply and will time out even
   while a human's actively watching - accepted tradeoff, matches what
   was asked for. */
#define LIVENESS_PING_MS      10000                                    // interval between liveness pings, ms
#define LIVENESS_TIMEOUT_MS   (30UL*1000UL)                            // max time without a pong before the channel is "not there"
#define LIVENESS_PING_BYTE     0x05   /* ASCII ENQ */                  // the ping byte value
#define LIVENESS_PONG_BYTE     0x06   /* ASCII ACK */                  // the expected pong byte value
#define ARD_TIMEOUT        240000                                      // (reserved diagnostic constant)
#define ARD_RAM_TOTAL       32768                                      // total board RAM, bytes, for diagnostic free-RAM percentage
#define RTC_EPOCH_SANE   1600000000L                                   // minimum epoch value considered a real (non-garbage) sync
#define APP_LINK_PUSH_MS      10000                                    // periodic app-link status push interval, ms

/* --- DIF (Link A) --- */
#define DIF_UDP_PORT             8439                                  // UDP port for the SmartTV<->Diffuser link
#define DIF_UDP_MAX_BUFFER_SIZE    64                                  // max buffer size for one diffuser-link UDP packet, bytes
#define DIF_UDP_TIMEOUT             100                                // per-attempt async send timeout, ms
#define DIF_MSG_MAX_LEN              48                                // max diffuser message length (legacy constant)
#define DIF_MODE_MAX                4                                  // number of selectable diffuser dispense modes
#define DIF_EFFECT_COUNT            8                                  // number of selectable diffuser effects
#define DIF_PARFUM_MAX_MIN        360                                  // maximum parfum-mode duration, minutes
#define DIF_MODE_OUT_OF_WATER       5                                  // synthetic mode value reported when the diffuser is out of water
#define DIF_MODE_NO_RESPONSE        6                                  // synthetic mode value reported when the diffuser stops responding
#define DIF_STATUS_CHECK_S          5                                  // periodic diffuser status-poll interval, seconds
#define DIF_IDLE_CHECK_S           10                                  // idle-pulse state-machine tick interval, seconds
#define DIF_LOG_INDEX_MAX          15                                  // number of entries kept in the diffuser trigger log
#define DIF_PENDING_ACK_MAX         4                                  // max in-flight relayed commands awaiting an ACK

/* Diffuser name-lookup tables (debug display only), PROGMEM. */
extern const char* const DIF_MODE_NAMES[DIF_MODE_MAX] PROGMEM;         // indexed 1-4 (DIF_MODE_MAX entries)
extern const char* const DIF_EFFECT_NAMES[DIF_EFFECT_COUNT + 1] PROGMEM; // indexed 0-DIF_EFFECT_COUNT directly by EE value
extern const char* const DIF_STRIP_STATUS_NAMES[11] PROGMEM;           // indexed 0-10 by stripStatusCode()

/* --- MQTT (HiveMQ Cloud) ---
   Two one-way topics (01_PROTOCOL.md SS5), not the original's single
   self-tagged duplex topic - no sender-tag byte needed, no "is this my own
   echo" check, raw v1 frame bytes on the wire (no base64). <deviceId> isn't
   pinned down in 01_PROTOCOL.md itself (flagged there as a real design
   choice, not exhaustively speced) - this rewrite uses the board's WiFi MAC
   (already unique per physical unit, needs no new EEPROM identity state);
   see NET::DeviceId(). */
#define MQTT_HOST       "cb6c04d1ec6d4bf7b31ec5533ff91102.s1.eu.hivemq.cloud" // HiveMQ broker hostname
#define MQTT_PORT       8883                                            // HiveMQ broker port (TLS)
#define MQTT_KEEPALIVE  30                                              // MQTT keepalive interval, seconds
#define MQTT_RETRY_MS   5000                                            // normal reconnect retry interval, ms
#define MQTT_BACKOFF_STREAK    3       /* consecutive Reconnect() failures before backing off */ // failure streak threshold before backing off
#define MQTT_BACKOFF_RETRY_MS  60000   /* retry interval once backed off - see Mqtt.cpp Reconnect() */ // backed-off retry interval, ms
#define MQTT_TOPIC_BASE     "fuzz/"                                     // shared prefix for every device's MQTT topics
#define MQTT_TOPIC_C2D_SUFFIX  "/b/c2d"                                 // controller-to-device topic suffix
#define MQTT_TOPIC_D2C_SUFFIX  "/b/d2c"                                 // device-to-controller topic suffix
#define MQTT_DEVICE_ID_MAX    17   /* "AABBCCDDEEFF" (12 hex chars) + NUL, rounded up */ // max device id string length, bytes
#define MQTT_BUF_SIZE   APP_UDP_MAX_BUFFER_SIZE                        // MQTT client packet buffer size, shared with the app-link buffer

/* --- EEPROM --- */
#define EE_START_READ_INDEX         5                                  // first EEPROM address used for real data (below is reserved)
#define EE_MEM_X                   50                                  // number of settings stored in the EEPROM settings array
#define EE_SAVE_TIME             60000UL                                // delay before a dirty setting is actually written, ms
#define EE_SAVE_DELAY_BETWEEN_CHUNKS 1                                 // delay between successive EEPROM write chunks, ms
#define EE_ADDR_SET      EE_START_READ_INDEX                            // base address of the settings array
#define EE_ADDR_COLOR    (EE_ADDR_SET     + EE_MEM_X)                  // base address of the per-LED stored-colour block
#define EE_ADDR_AMBIENT  (EE_ADDR_COLOR   + (LED_NUM << 2))            // base address of the per-LED ambient-colour block
#define EE_ADDR_UDP      (EE_ADDR_AMBIENT + (LED_NUM << 2))            // base address of the UDP-selection bitmask block
#define EE_ADDR_MOTION   (EE_ADDR_UDP     + 4)                          // base address of the motion-related settings block
#define EE_ADDR_MAX      (EE_ADDR_MOTION  + 3)                          // end address of the original (low) EEPROM region
// Schema version + per-region CRC16 added vs the original (00_PLAN.md SS4.2) -
// anchored right after the existing low region, before the two blocks that
// grow from the high end (self-test, MQTT creds), so nothing else shifts.
#define EE_SCHEMA_VERSION 1                                             // current EEPROM schema version number
#define EE_ADDR_SCHEMA_VER  EE_ADDR_MAX                                 // address of the stored schema-version byte
#define EE_ADDR_CRC16       (EE_ADDR_SCHEMA_VER + 1)                    // address of the stored region CRC16 (2 bytes)
#define EE_ADDR_LOW_END     (EE_ADDR_CRC16 + 2)                         // end address of the schema-versioned low region

#define MQTTCRED_USER_MAX      32                                       // max stored MQTT username length, chars
#define MQTTCRED_PASS_MAX      32                                       // max stored MQTT password length, chars
#define MQTTCRED_MAGIC       0xA5                                       // validity marker byte for the credential EEPROM block
#define MQTTCRED_BLOCK_SIZE  (1 + (MQTTCRED_USER_MAX + 1) + (MQTTCRED_PASS_MAX + 1)) // total credential block size: magic + user + pass
#define EE_TEST_MAGIC        0xE7                                       // validity marker byte for the self-test EEPROM block
#define EE_TEST_BLOCK_SIZE   6                                          // size of the self-test EEPROM block, bytes

#define CheckTIME  10                                                   // BME280 periodic read interval, seconds
#define TESTMODE_DURATION  120000                                       // duration a forced test mode stays active before auto-releasing, ms

// Requested tick interval for colour/brightness animation tasks (manual
// LED_SET_COLOR/BRIGHTNESS fades, TV-on/off ambient effects, dual-colour
// shake, lux-triggered brightness changes). Used to be per-purpose EE
// settings (EE_TV_ON/OFF_BR_CL_DEL) - fixed here instead since Led.cpp's
// dynamicInc() already scales the per-tick STEP SIZE to whatever distance
// each individual change needs to travel, so total animation duration no
// longer depends on tuning this value - it only needs to be "fast enough
// to look smooth," same reasoning as SMOOTH_CHANGE_TICKS in Led.cpp. Real
// achieved tick rate is capped by the rest of loop() regardless of what's
// requested here (WiFi/MQTT/other module Check() calls share the same
// single loop) - see Led.cpp's dynamicInc() comment for live-measured
// numbers.
#define SMOOTH_CHANGE_TICK_MS  15                                       // requested per-tick delay for every color/brightness animation

/* =========================================================================== */
/* ENUMS                                                                        */
/* =========================================================================== */
enum Status { motAUTOOFF, motOFF, motON, motCOM, motBED };            // motion subsystem status values
enum DIF_TriggerBy { difTrigTV, difTrigUDPRAW, difTrigMotion, difTrigAmbient, difTrigIdle }; // diffuser trigger-source log values
enum NET_WiFiStatus { netWifiOK, netWifiLost, netWifiRetrying };      // WiFi connection status values
enum NET_RtcStatus  { rtcOK, rtcRETRY, rtcRETRYING };                  // NTP/RTC sync status values
typedef enum { EE_TYPE_ONOFF, EE_TYPE_NUMERIC } EE_SettingType;       // setting widget type: on/off switch or numeric

// Term log severity - first hex digit of the app protocol's log envelope.
// ERR/WRN/INF/DBG are filterable in the app; SEC/GAP are layout-only records.
enum APP_LogLevel {                                                    // console/Telnet log severity levels
    APP_LOG_ERR = 0, APP_LOG_WRN = 1, APP_LOG_INF = 2,                // error, warning, information
    APP_LOG_DBG = 3, APP_LOG_SEC = 4, APP_LOG_GAP = 5                 // debug, section title, blank line
};
// Term log source - 2 hex digits of the envelope; the app renders the
// module-name tag from this id rather than a text prefix.
enum APP_LogSource {                                                   // console/Telnet log source module ids
    APP_SRC_SYS = 0x00, APP_SRC_NET = 0x01, APP_SRC_RTC = 0x02, APP_SRC_EE = 0x03, // system, WiFi, clock, EEPROM
    APP_SRC_APP = 0x04, APP_SRC_LED = 0x05, APP_SRC_TV = 0x06, APP_SRC_MOTION = 0x07, // app link, LEDs, TV, motion
    APP_SRC_LUX = 0x08, APP_SRC_DIF = 0x09, APP_SRC_UDPRAW = 0x0A, APP_SRC_AMBIENT = 0x0B, // light sensor, diffuser, ambilight, ambient mode
    APP_SRC_BME = 0x0C, APP_SRC_TASK = 0x0D, APP_SRC_HB = 0x0E, APP_SRC_TEST = 0x0F // climate sensor, scheduler, HeartBeat, test mode
};
enum __testmode {                                                      // forceable test-mode values (SET_TEST_MODE opcode)
    _testmode_none, _testmode_tvOn, _testmode_tvOff, _testmode_udpraw, // no test, TV on, TV off, ambilight
    _testmode_motionCom, _testmode_motionBed, _testmode_dif, _testmode_lux, // COM motion, BED motion, diffuser, light level
};

enum EE_Settings {                                                      // setting id -> symbolic name mapping (Arduino/EEPROM identity)
    EE_TV_ON_EFF = 0, EE_TV_OFF_EFF = 1, EE_TV_OFF_TIME = 2, EE_TV_BR_TV = 17, // TV: on effect, off effect, off step time, TV-ring brightness
    EE_TV_BR_COM = 3, EE_TV_BR_UCOM = 4, EE_TV_BR_BED = 5, EE_TV_BR_LAMP = 6, // brightness of the COM, UCOM, BED and LAMP zones
    EE_TV_RANDOM_COLOR_START = 15,                                    // TV start colours: 0 stored, 1 random, 2 random pair
    // ids 23-26 (EE_TV_ON/OFF_BR_CL_DEL/INC), 27-28 (EE_MOTION_BR_CL_DEL/INC),
    // 29-30 (EE_UDPRAW_BR_CL_DEL/INC), and 11-12 (EE_OTHER_BR_CL_DEL/INC) are
    // intentionally left unused, not reassigned - Led.cpp's dynamicInc() +
    // the shared SMOOTH_CHANGE_TICK_MS constant replaced the fixed
    // step-per-tick and per-task interval every one of these used to
    // configure (TV/Motion/UDPRAW/ambient-mode fades all funnel through
    // the same TG_COLOR()/TG_BRIGHTNESS() primitives). Id 13 (was
    // EE_OTHER_BRIGHTNESS_AUTO) joins them - the lux-brightness boost is now
    // the fixed LUX_BRIGHTNESS_INCREASE_MAX constant, not app-adjustable.
    // Ids stay reserved rather than renumbering everything else and
    // shifting stored EEPROM offsets on devices already flashed with the
    // old layout.
    EE_MOTION_ON_EFF = 20, EE_MOTION_BRIGHTNESS = 7, EE_MOTION_ON_TIME = 8, // motion: effect, brightness, on time in seconds
    EE_MOTION_RANDOM_COLOR = 10, EE_MOTION_DIVIDE_BRIGHTNESS = 16, EE_MOTION_RENEW_COLOR_TIME = 18, // motion: random colour, dimmed edges, colour renewal in seconds
    EE_MOTION_AUTO_OFF_TIME = 19,                                     // motion: auto-off time in minutes
    EE_HB_DUAL_COLOR = 31, EE_HB_EFFECT = 32, EE_HB_EFFECT_SPEED = 33, EE_TV_ON_HB_EFF = 34, // HeartBeat: dual colour, idle effect, frame time, TV-on effect
    EE_UDPRAW_AMBILIGHT_BRIGHTNESS_MAX = 9,                           // ambilight brightness limit
    EE_DIF_EFFECT = 35, EE_DIF_BRIGHTNESS = 43, EE_DIF_SPEED = 44,    // diffuser strip: effect, brightness, speed
    EE_DIF_MODE_TV = 36, EE_DIF_MODE_MOTION = 37, EE_DIF_MODE_UDPRAW = 38, EE_DIF_MODE_AMBIENT = 39, // diffuser mode per light source (0 = off)
    EE_DIF_IDLE_WAIT_MIN = 40, EE_DIF_IDLE_ON_MIN = 41, EE_DIF_IDLE_MODE = 42, // diffuser idle pulse: wait time, on time, mode
    EE_OTHER_TO_OFF_TIME = 14, EE_OTHER_AMBIENT_MODE_TIME = 21, EE_OTHER_LED_FPS = 22, // light-off delay, ambient hold time, frame-rate preset
    // Heartbeat's own dual-color brightness - was reserved/unused (id 45,
    // part of the 45-49 expansion block below), now claimed. Same pattern
    // as EE_TV_BR_TV/COM/UCOM/BED/LAMP: only consumed by
    // Led.cpp's setDualColorMapping(), which is the single place that pulls
    // every zone's dual-color brightness fresh from EEPROM.
    EE_HB_BRIGHTNESS = 45,                                            // HeartBeat brightness in dual-colour mode
    EE_HB_MAX = 46, EE_TV_MAX = 47, EE_DIF_MAX = 48,                  // maximum brightness of HeartBeat, the 12 V strips and the diffuser, LED_MAX_LOWEST..255
};

/* =========================================================================== */
/* STRUCTS                                                                      */
/* =========================================================================== */
typedef struct LEDx {                                                  // LED subsystem's full state
    bool     Enabled  = true;                                          // global LED-strip enable/disable
    bool     NeedsUpdate = false;                                      // true when a full refresh is pending
    uint8_t  Selected[(LED_NUM + 7) / 8];                              // app-selected LED bitmask
    uint8_t  PixelOrder[LED_NUM - LED_HB_NUM_FAKE];                    // shuffled main-LED order, for sequence effects
    uint8_t  HeartbeatOrder[LED_HB_NUM];                                // shuffled HB-pixel order, for sequence effects
    CRGB     CurrentColor[LED_NUM_TOTAL];                               // live-rendered color per physical pixel
    uint8_t  CurrentBrightness[LED_NUM_TOTAL];                          // live-rendered brightness per physical pixel
    CRGB     TargetColor[LED_NUM_TOTAL];                                // in-flight animation target color per pixel
    CRGB     StoredColor[LED_NUM];                                     // last app-set / EEPROM-persisted color per logical LED
    uint8_t  StoredBrightness[LED_NUM];                                // last app-set / EEPROM-persisted brightness per logical LED
    CRGB     AmbientBackgroundColor[LED_NUM];                          // ambient-mode background color per logical LED
    uint8_t  AmbientBackgroundBrightness[LED_NUM];                     // ambient-mode background brightness per logical LED
    CRGB     StreamColor;                                               // averaged ambilight stream color (non-TV zones)
    uint8_t  StreamBrightness;                                          // averaged ambilight stream brightness (non-TV zones)
    uint32_t LastUpdateTime;                                            // timestamp of the last state change
    uint32_t LastRefreshTime;                                           // timestamp of the last periodic full refresh

    uint8_t  Changed[(LED_NUM + 7) / 8];                                // dirty bitmask, pending EEPROM color write
    bool     DeltaMode = true;                                          // true while only-changed-pixel telemetry is enabled
} LEDx;                                                               // LED state type

typedef struct LISENSx {                                                // light sensor subsystem's full state
    int16_t  Average     = 0;                                         // current sampling-window average ADC reading (0-4095)
    uint8_t  Lux         = 1;                                         // currently classified lux level, 1-4
    uint32_t SampleCount = 0;                                          // samples accumulated in the current window
    uint32_t SampleSum   = 0;                                          // running sum of the current window's samples
    SCHED::TaskId TaskID = SCHED::TASK_ID_NONE;                        // scheduler task id for the periodic sampling task
} LISENSx;                                                            // light sensor state type

typedef struct UDPRAWx {                                                // ambilight/UDPRAW stream subsystem's full state
    bool     Status   = false;                                         // true while a stream is currently active
    uint32_t LastCheck;                                                 // timestamp of the last frame received
    uint8_t  InitTime[6];                                               // {HH,MI,SS,DD,MM,YY} the stream last activated
    uint8_t  CachedBrightness = 0;                                     // cached lux-adjusted brightness ceiling for the stream
    float    Fps      = 0.0f;                                          // most recently measured stream frame rate
} UDPRAWx;                                                            // ambilight state type

typedef struct TV_LOGx {                                                // one entry in TV::State.LOG
    uint32_t epoch;                                                     // event timestamp, Unix epoch
    uint16_t PinValueBefore : 15;                                     // scaled pin reading before the transition (0-273)
    uint16_t Event : 1;                                               // 1=ON, 0=OFF, packed so one entry is 8 bytes instead of 16
    uint16_t PinValueAtTrigger;                                       // scaled pin reading at the moment of trigger
} TV_LOGx;                                                            // TV log entry type

typedef struct TVx {                                                    // TV on/off detection subsystem's full state
    bool     ReadPin; bool Status; bool LastStatus;                    // raw debounced reading, committed status, previous raw reading
    int16_t  PinValue;                                                // current scaled pin reading
    int16_t  PrevPinValue;                                            // previous scaled pin reading
    uint32_t LastDebounceTime;                                          // timestamp the debounce timer last restarted
    uint32_t LastReadStatus;                                            // timestamp of the last debounced evaluation
    uint32_t CountdownTimer;                                            // shared countdown timer for TV-off effects 4/5
    bool     Transitioning = false;                                     // true while an on/off sequence is in flight
    TV_LOGx  LOG[TV_LOG_INDEX_MAX];                                     // ring buffer of recent on/off events
} TVx;                                                                // TV state type

typedef struct MOTION_LOGx {                                            // one entry in MOTION::State.LOG
    uint32_t epoch;                                                     // event timestamp, Unix epoch
    uint8_t  TriggerBy;                                                 // which sensor/source triggered this event
} MOTION_LOGx;                                                        // motion log entry type

typedef struct MOTIONx {                                                // motion detection subsystem's full state
    uint8_t     Status        = motON;                                 // current motion status (motOFF/motON/motCOM/motBED/motAUTOOFF)
    bool Trigger;                                                       // true while a sensor is currently triggered
    uint8_t TriggerBy;                                                  // which sensor triggered the current event
    uint32_t TriggerTime;                                               // timestamp the current trigger began
    uint32_t LastCheck;                                                 // timestamp of the last periodic check
    uint32_t LastChangeColor;                                           // timestamp of the last renewed random color
    uint32_t AutoOffTime;                                               // timestamp the auto-off timer expires
    CRGB        Color;                                                  // currently active motion color
    bool        Transitioning = false;                                 // true while an on/off animation is in flight
    MOTION_LOGx LOG[MOTION_LOG_INDEX_MAX];                              // ring buffer of recent trigger events
} MOTIONx;                                                            // motion state type

typedef struct BME280x { float Temperature; float Humidity; } BME280x; // BME280 sensor subsystem's full state
typedef struct NETx  { uint8_t ConnectTime[6]; } NETx;                  // last-saved WiFi connect timestamp, {HH,MI,SS,DD,MM,YY}
typedef struct DATEx { uint8_t time[6]; } DATEx;                        // current date/time, {HH,MI,SS,DD,MM,YY}

#define APP_DEDUP_SLOTS 8                                             // commands remembered for the retransmit check (01_PROTOCOL.md section 2)
typedef struct APP_SEQx { uint32_t time; uint8_t seq; uint8_t result; bool valid; } APP_SEQx; // one already-executed command

typedef struct APPx {                                                 // app-link protocol subsystem's full state
    char     RecvBuff[APP_UDP_MAX_BUFFER_SIZE];                        // shared receive buffer for incoming app-link frames
    uint8_t  SelectedLedCache[LED_NUM];                                 // cached list of currently-selected LED indices
    uint8_t  SelectedCount;                                           // number of valid entries in SelectedLedCache
    bool     SelectedCacheDirty;                                        // true when SelectedLedCache needs rebuilding
    APP_SEQx Seen[APP_DEDUP_SLOTS];                                   // ring of the last executed commands, a retransmit is re-acked but never re-run
    uint8_t  SeenNext;                                                // ring slot the next command is written to
    bool     Suspended;                                                 // true while the app-link is suspended (app gone silent)
    SCHED::TaskId KeepAliveID;                                          // scheduler task id for the keep-alive ping task
    bool     SaveFailed;                                                // true if the last EEPROM save did not verify
    uint8_t  ActiveProtocol;                                            // currently active transport (APP_TRANSPORT_UDP/MQTT)
    uint8_t  RxProtocol;                                                // transport the most recent frame arrived on
    bool     ColorSyncPending;                                          // true while a TELEM_COLOR_SYNC push is due
    uint32_t ColorSyncLast;                                             // timestamp of the last color-sync push
} APPx;                                                               // app-link state type

typedef struct DIF_LOGx {                                               // one entry in DIF::State.LOG
    uint32_t epoch;                                                     // event timestamp, Unix epoch
    uint8_t  Mode;                                                      // dispense mode used
    uint8_t  Effect;                                                    // dispense effect used
    uint8_t  TriggerBy;                                                 // which source triggered this dispense
} DIF_LOGx;                                                           // diffuser log entry type

typedef struct DIF_Colorx { uint8_t r1, g1, b1, r2, g2, b2; } DIF_Colorx; // one/two RGB colors to hand off to the diffuser

typedef struct DIFx {                                                   // diffuser link subsystem's full state
    uint8_t  Mode;                                                      // last reported diffuser dispense mode
    bool     ForcedShutdown;                                            // last reported force-shutdown lock state (app's "shut down for this session" option)
    uint16_t ParfumMin;                                                 // last reported parfum-mode remaining minutes
    uint8_t  StripStatus;                                               // last reported diffuser strip status
    uint32_t LastStatusTime;                                            // timestamp of the last received status reply
    uint32_t LastRequestTime;                                           // timestamp of the last sent status request
    uint32_t IdleTimerReset;                                            // timestamp the idle-wait timer last restarted
    bool     IdlePulseActive;                                           // true while an idle-pulse "on" phase is running
    uint32_t IdlePulseStart;                                            // timestamp the current idle pulse started
    uint8_t  CmdSeq;                                                    // rolling sequence counter for outgoing diffuser commands
    uint8_t  PendingCmdSeq[DIF_PENDING_ACK_MAX];                        // in-flight commands' own sequence ids, awaiting ACK
    uint8_t  PendingAppSeq[DIF_PENDING_ACK_MAX];                        // matching app-side sequence ids to relay each ACK to
    uint8_t  PendingCount;                                              // number of valid entries in the pending-relay queue
    uint8_t  CmdResult;                                                 // result code of the last diffuser ACK, for local diagnostics
    DIF_LOGx LOG[DIF_LOG_INDEX_MAX];                                    // ring buffer of recent trigger events
    uint16_t UsageAccumMin;                                             // accumulated (mode-weighted) usage minutes since last refill
    uint16_t UsageAvgMin;                                               // rolling average completed-cycle minutes
    uint8_t  UsageRefillCount;                                          // refill history count, 0-10
    uint16_t UsageTotalRefills;                                         // lifetime refill count
} DIFx;                                                               // diffuser link state type

typedef struct ARDx { uint32_t LastReceive; uint32_t LastUdpReceive; } ARDx; // app-link liveness timestamps, any transport / UDP only
typedef struct AMx  { bool Status = false; } AMx;                       // ambient-mode toggle state
typedef struct EEx { int Index = EE_START_READ_INDEX; SCHED::TaskId tID = SCHED::TASK_ID_NONE; bool BootMismatch = false; } EEx; // EEPROM subsystem's state
typedef struct { uint8_t id; const char* name; EE_SettingType type; uint8_t index; } EE_SettingDef; // one setting's metadata table entry

typedef struct MQTTx {                                                  // MQTT transport subsystem's full state
    bool     Up;                                                        // true while the broker session is connected
    uint32_t LastTry;                                                   // timestamp of the last connect attempt
    bool     RxPending;                                                 // true while a staged received frame awaits Dispatch()
    int      RxLen;                                                     // length of the staged received frame
    // Consecutive Reconnect() failures - backs the retry interval off once
    // this crosses MQTT_BACKOFF_STREAK, so a run of rejected/unreachable
    // attempts (each a blocking TLS connect, up to several seconds) can't
    // keep re-firing every MQTT_RETRY_MS and starve loop() of time UDP/LED/
    // TV handling also needs. Reset to 0 on the next successful connect.
    uint8_t  FailStreak;                                                // consecutive Reconnect() failure count
} MQTTx;                                                              // MQTT state type

typedef struct MQTTCREDx {                                              // MQTT credential provisioning subsystem's full state
    char user[MQTTCRED_USER_MAX + 1];                                  // currently cached MQTT username
    char pass[MQTTCRED_PASS_MAX + 1];                                  // currently cached MQTT password
    bool valid;                                                         // true once a verified pair has been loaded/saved
} MQTTCREDx;                                                          // MQTT login type

// HBx - a second, HB-specific scratch beyond the generic per-task
// SCHED::Scratch. Both the 14 idle HB effects (Hb.cpp) AND the TV-on HB
// helper functions (T_EFFECT_H_FadeOn/CenterBloom/LinearSweep/QuadPoint in
// Tv.cpp) read/write HB::State.Phase/ParamA alongside their own task's
// Scratch (e.g. effect 2 "Heartbeat" uses HB::State.Phase as "how many
// beats this cycle" while its own Scratch.phase tracks "which stage of the
// current beat"; T_EFFECT_H_CenterBloom uses HB::State.ParamA as the
// expansion-pair index). Kept as a dedicated global, not folded into
// Scratch, because - unlike the original TASKx problem - only ONE HB
// effect/helper is EVER active at a time (dispatched directly by function
// pointer, not via separate scheduled tasks), so there's no cross-task
// collision risk here to fix.
typedef struct HBx { int Phase = 0; int ParamA = 0; SCHED::TaskId TaskID = SCHED::TASK_ID_NONE; } HBx; // HB effect engine's dedicated scratch state

/* --- TELNET (new capability - see 00_PLAN.md SS9 R1) --- */
#define TELNET_PORT   23                                                // Telnet server listening port
// Verbosity gates termMsgLog()'s Telnet mirror only (see AppLink.cpp) -
// 0 normal (ERR/WRN/INF), 1 debug (+DBG), 2 verbose (+SEC/GAP). Neither
// EEPROM-persisted, same as Enabled - always starts at normal (0) on boot.
typedef struct TELNETx { bool Enabled = false; uint8_t Verbosity = 0; } TELNETx; // SmartTV's own Telnet console state

/* =========================================================================== */
/* GLOBAL STATE - extern declarations (defined in Globals.cpp)                 */
/* =========================================================================== */
extern uint32_t TimeNow;                                                // cached millis() snapshot, refreshed once per loop()
extern bool     NET_Connected;                                          // cached WiFi connectivity state
extern uint32_t NET_LastCheck;                                          // timestamp of the last NET_Connected cache refresh
extern __testmode TestMode;                                             // currently-forced test mode
extern SCHED::TaskId TestMode_tID;                                      // scheduler task id backing the active test mode's timeout
namespace LED { extern LEDx State; }                                    // LED subsystem's single state instance
extern Adafruit_NeoPixel stripFront;                                    // front strip: TV ring + COM + UCOM
extern Adafruit_NeoPixel stripBack;                                     // back strip: BED + LAMP zones
extern Adafruit_NeoPixel stripHB;                                       // dedicated HeartBeat strip
namespace LISENS { extern LISENSx State; }                             // light sensor subsystem's single state instance
namespace HB { extern HBx State; }                                     // HeartBeat effect engine's single scratch-state instance
extern const unsigned int LIGHT_SENS_LUX[3];                           // ADC threshold table separating the 4 lux brackets
extern const uint8_t LIGHT_SENS_RISE[3];                               // per-threshold hysteresis margin for a brighter level
extern const uint8_t LIGHT_SENS_DROP[3];                               // per-threshold hysteresis margin for a darker level
// Index 0 = Lux level 1 (darkest, offset 0 - dial value passes through
// untouched), ... index 3 = Lux level 4 (brightest). The old default (150,
// fed through a straight map() from Lux level 1) saturated almost any dial
// to full brightness by Lux level 2, barely a gradient at all.
// setPixel()'s own LED_BRIGHTNESS_MAX clamp remains the actual current-draw
// safety backstop, regardless of these values.
extern const uint8_t LUX_BRIGHTNESS_OFFSET[4];                         // per-lux-level brightness offset table
namespace UDPRAW { extern UDPRAWx State; }                             // ambilight/UDPRAW stream subsystem's single state instance
extern WiFiUDP UDPRAW_UDP;                                               // UDP socket for the ambilight stream
extern const int UDPRAW_BuffSize;                                       // size of the shared ambilight receive buffer, bytes
extern uint8_t UDPRAW_Buffer[];                                          // shared ambilight receive buffer
namespace TV { extern TVx State; }                                      // TV on/off detection subsystem's single state instance
namespace MOTION { extern MOTIONx State; }                             // motion detection subsystem's single state instance
namespace APP { extern AMx Am; }                                        // ambient-mode toggle state
namespace APP { extern APPx State; }                                    // app-link protocol state
extern WiFiUDP APP_UDP;                                                  // UDP socket for the phone-app link
extern IPAddress APP_RECV_IP;                                           // last sender IP seen on APP_UDP
namespace DIF { extern DIFx State; }                                    // diffuser link subsystem's single state instance
extern WiFiUDP DIF_UDP;                                                  // UDP socket for the SmartTV<->Diffuser link
extern IPAddress DIF_TARGET_IP;                                         // fixed diffuser IP address
namespace APP { extern ARDx Ard; }                                      // app-link liveness tracking
namespace TELNET { extern TELNETx State; }                             // SmartTV's own Telnet console state instance
extern WiFiServer TELNET_Srv;                                           // Telnet server socket
extern WiFiClient TELNET_Cli;                                           // the single connected Telnet client, if any
namespace NET { extern NETx Wifi; }                                     // NET subsystem's WiFi-connect-timestamp state
namespace NET { extern DATEx Date; }                                    // NET subsystem's current-date/time state
extern WiFiUDP RTC_UDP;                                                  // UDP socket used by the NTP client
extern NTPClient RTC_TimeClient;                                        // NTP client instance
extern BME280I2C bme280sensor;                                          // the BME280 sensor driver instance
extern uint8_t NET_WifiSt;                                              // current WiFi connection status
extern uint8_t RTC_Status;                                              // current NTP/RTC sync status
namespace MQTT { extern MQTTx State; }                                  // MQTT transport subsystem's single state instance
extern WiFiSSLClient MQTT_Net;                                          // TLS-wrapped network client for the MQTT connection
extern PubSubClient  MQTT_Cli;                                          // MQTT client instance
namespace BME { extern BME280x State; }                                // BME280 sensor subsystem's single state instance
namespace EE { extern EEx State; }                                     // EEPROM subsystem's single state instance
extern uint8_t EE_SET[EE_MEM_X];                                        // in-RAM mirror of every setting's current value
extern uint8_t EE_Changed[(EE_MEM_X + 7) / 8];                          // dirty bitmask, one bit per setting
extern uint8_t EE_ColorChanged[(LED_NUM + 7) / 8];                      // dirty bitmask, one bit per LED color
extern uint8_t EE_AmbientChanged[(LED_NUM + 7) / 8];                    // dirty bitmask, one bit per LED ambient color
extern bool EE_UdpChanged;                                              // true while the UDP-selection bitmask needs an EEPROM write
extern bool EE_MotionChanged;                                           // true while motion-related settings need an EEPROM write
extern const EE_SettingDef EE_SETTINGS_TABLE[EE_MEM_X];                // metadata table for every setting
namespace MQTTCRED { extern MQTTCREDx State; }                         // MQTT credential provisioning subsystem's single state instance

extern const char WIFI_SSID[];                                          // WiFi SSID, PROGMEM
extern const char WIFI_PASS[];                                          // WiFi password, PROGMEM
extern const char MQTT_DEVICE_ID[];                                     // fixed per-deployment MQTT device id, PROGMEM
