// File: _rmk_Diffuser.ino
// Description: WeMos D1 Mini - WiFi + OTA + UDP (binary, see _rmk_Shared/01_PROTOCOL.md) +
//              Telnet + diffuser virtual buttons. Clean-room rewrite of
//              _ArduinoSide/_FuZzAPP_Diffuser - see _rmk_docs/00_PLAN.md for the target
//              architecture and _rmk_docs/02_REGRESSION.md SS B for the behaviour this
//              must preserve.
//
//              Module split (was one file - see src/*.h/*.cpp):
//                Log        debug output sink (Serial + Telnet)
//                Strip      WS2812 rendering/effects
//                ModeButton virtual MODE button state machine
//                Buzzer     buzzer confirmation detection
//                Usage      refill tracking + EEPROM (now schema-versioned + CRC16)
//                Parfum     timed insist dispense mode
//                Diag       Link A read-only diagnostics
//                Wifi       WiFi connect/reconnect sequencing + OTA
//                ProtoLink  Link A binary protocol (replaces the old ASCII "Dx"/"#SS" scheme)
//                Telnet     console (port 23) - unchanged, this one already worked
//                Test       self-test ("T", DIF_TEST_MODE builds only)
//
//              GPIO bridge <-> diffuser (unchanged from production):
//                OUT MODE_PIN D6   short 100ms = advance mode    long 2000ms = shutdown
//                IN  BUZZER  A0    1 beep = mode confirmed        >1 beep = shutdown
//              LED: WiFi OK -> solid OFF (active-LOW), WiFi lost -> blink (500 ms)
//              STRIP: WS2812 x10 on STRIP_PIN
//
// What this sketch does:
//              Turns a stock aroma diffuser into a network device without opening its
//              electronics to anything but two wires. The board "presses" the diffuser's own
//              MODE button and listens to its buzzer to learn whether the press worked, so
//              it always knows which mode (off, M1-M4) the diffuser is in. On top of that it
//              drives a 10-pixel light strip, runs a timed parfum window, detects an empty
//              tank from an early shutdown, and counts running time between refills.
//
// Pins:        D6 MODE button (open = released, LOW = pressed)    A0 buzzer sense
//              D5 WS2812 data                                     LED_BUILTIN status LED
// Network:     UDP 8439 binary commands and status (_rmk_Shared/01_PROTOCOL.md),
//              TCP 23 Telnet console, ArduinoOTA for updates over WiFi
// Storage:     refill history and running time in EEPROM, checked by version + CRC16
//
// How it runs: loop() calls one short tick function per module. Each tick compares its own
//              timestamp and returns at once when it is not due, so nothing waits. Only
//              setup() may block (WiFi, up to 30 s). A mode change is a small state machine:
//              press, wait for the beep (3 s at most), then press again until the target
//              mode is reached. Time checks subtract timestamps, so they stay correct when
//              millis() starts again from 0 after about 49.7 days.
// Author: FuzzBC
// Date: 2026-08-27

#include "_rmk_Diffuser_DEF.h"     // compile-time constants/macros/string tables
#include "src/Globals.h"           // extern global state shared across modules
#include "src/Log.h"               // debug output sink (Serial + Telnet)
#include "src/Strip.h"             // WS2812 rendering/effects
#include "src/ModeButton.h"        // virtual MODE button state machine
#include "src/Buzzer.h"            // buzzer confirmation detection
#include "src/Usage.h"             // refill tracking + EEPROM
#include "src/Parfum.h"            // timed insist dispense mode
#include "src/Wifi.h"              // WiFi connect/reconnect sequencing + OTA
#include "src/ProtoLink.h"         // Link A binary protocol
#include "src/Telnet.h"            // console (port 23)
#include <ArduinoOTA.h>            // over-the-air firmware update support
#include <EEPROM.h>                // persisted usage/refill-history storage

/**
 * Arduino framework entry point - runs once at boot.
 * Initializes Serial, pins, the LED strip, WiFi/OTA, the UDP protocol
 * socket, the buzzer ADC baseline calibration, and EEPROM-persisted usage
 * state, then seeds every periodic tick timer to the current millis().
 *
 * @returns void.
 */
void setup() {                                                        // runs once after power-on or reset
    Serial.begin(115200);                                              // start the debug/console UART at 115200 baud
    delay(100);                                                        // let the UART line settle before the first print
    LOG::logMsg("BOOT", "fuZz D1 Mini (rmk) starting...");            // announce boot start to Serial/Telnet log sinks

    pinMode(LED_PIN,   OUTPUT); digitalWrite(LED_PIN, HIGH);          // status LED as output, start off (active-LOW)
    pinMode(MODE_PIN,  INPUT);                                        // virtual MODE button pin as input (driven low to "press")

    g_strip.begin();                                                   // initialize the WS2812 strip driver
    g_strip.show();                                                    // push the initial (blank) frame to the LEDs

    WIFI::connectWiFi();                                              // blocking WiFi connect with timeout, during setup only
    WIFI::setupOTA();                                                 // configure and start ArduinoOTA with its callbacks

    PROTOLINK::udpOpen();                                             // open the Link A UDP socket, idempotent

    long sum = 0;                                                      // accumulator for buzzer ADC baseline samples
    for (int i = 0; i < BUZZER_CAL_SAMPLES; i++) { sum += analogRead(BUZZER_PIN); delay(2); } // sample the buzzer line at rest
    g_buzBaseline = sum / BUZZER_CAL_SAMPLES;                        // average the samples into the resting baseline
    LOG::logMsg("BUZZ", "baseline: %d", g_buzBaseline);              // report the calibrated baseline value

    EEPROM.begin(EE_USAGE_SIZE);                                     // reserve the EEPROM emulation region for usage state
    USAGE::loadUsageFromEeprom();                                    // load/validate persisted usage state via schema+CRC check

    unsigned long now = millis();                                     // reference time for seeding every periodic tick timer
    g_tWifi = g_tLed = g_tBuzzer = g_tUsage = now;                  // seed the main loop's periodic-check timers
    g_usageLastTickMs = g_usageLastSaveMs = g_usageLastCheckMs = now; // seed the usage-tracking module's own timers
    if (g_powered) g_powerOnMs = now;                                // if already considered powered, start the power-on clock now

    LOG::logMsg("BOOT", "done - modes 0-%u, strip x%u LEDs", MODE_MAX, STRIP_LED_COUNT); // report the configured mode/strip range
    LOG::logMsg("DIF", "powered=%s mode=%s strip=%s",                // report the initial diffuser/strip state
              g_powered ? "true" : "false",                          // whether the diffuser is considered powered
              MODE::modeName(g_mode),                                // the current mode's display name
              g_stripMode == STRIP_OFF ? "off" : "on");             // whether the strip is currently off or on
}

/**
 * Arduino framework entry point - runs repeatedly forever after setup().
 * Services OTA and the UDP protocol link every iteration, then ticks every
 * subsystem state machine at its own fixed interval (WiFi, LED, buzzer,
 * usage accumulation, mode button, parfum timer, Telnet console, and the
 * strip's various animated effects), and finally checks for a Serial
 * console command line.
 *
 * @returns void.
 */
void loop() {                                                         // runs forever; nothing in here may wait for long
    unsigned long now = millis();                                     // current time, read once per iteration for consistency

    ArduinoOTA.handle();                                              // service any pending OTA update request
    PROTOLINK::tick();                                                // poll UDP socket, parse and dispatch one Link A frame, send ACK

    if (now - g_tWifi   >= WIFI_CHECK_MS)  { g_tWifi   = now; WIFI::tickWifi();   } // periodic WiFi-loss detection/reconnect
    if (now - g_tLed    >= LED_BLINK_MS)   { g_tLed    = now; WIFI::tickLed();    } // periodic status LED blink/solid update
    if (now - g_tBuzzer >= BUZZER_SAMPLE_MS){ g_tBuzzer = now; BUZZ::tickBuzzer(); } // periodic buzzer ADC sampling
    if (now - g_tUsage  >= USAGE_TICK_MS)  { g_tUsage  = now; USAGE::tickUsageAccum(); } // periodic usage-time accumulation/checkpoint

    MODE::tickPinRelease();                                           // release the MODE pin back to input after its hold duration
    WIFI::tickWifiConnecting();                                       // poll non-blocking WiFi connect progress, finish when connected
    WIFI::tickWifiSequence();                                         // step the MODE button through post-connect calibration presses
    MODE::tickModeTimeout();                                          // detect a pending mode-press buzzer-confirm timeout
    MODE::tickWaitingOn();                                            // start a turn-on that waited for a shutdown to finish
    PARFUM::tickParfum();                                             // check the parfum timer for expiry, trigger natural stop
    TELNET::tickTelnet();                                             // accept a Telnet client and read/dispatch incoming lines

    STRIP::tickStripWifiCue();                                       // drive the WiFi-connecting rainbow cue animation
    STRIP::tickStripEffect();                                        // drive the active animated effect (0-7) animation frame
    STRIP::tickStripOowChase();                                      // drive the out-of-water single-LED chase animation
    STRIP::tickStripParfumBreathe();                                 // drive the parfum breathing fill/drain animation
    STRIP::tickStripFade();                                          // fade current LED colours toward their targets

    TELNET::tickSerial();                                             // collect Serial console characters without blocking, dispatch each full line
}
