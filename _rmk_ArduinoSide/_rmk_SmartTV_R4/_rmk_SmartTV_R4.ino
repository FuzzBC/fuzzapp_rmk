/* ------------------------------------------------------------------------ */
/* _rmk_SmartTV_R4.ino -- module-split rebuild                              */
/* FuZzAPP SmartTV R4 -- Arduino UNO R4 WiFi                                */
/* ------------------------------------------------------------------------ */
/*
 * WHAT THIS SKETCH DOES
 *   Runs the light installation around the TV. It lights the TV ring, the
 *   ceiling zones and the HeartBeat strip, and decides on its own when to do
 *   so: when the TV turns on or off, when somebody walks by, when the PC sends
 *   an ambilight stream, or when the phone app asks for it. It also measures
 *   room light, temperature and humidity, remembers all settings through a
 *   power cut, and passes commands on to the aroma diffuser board.
 *
 * HARDWARE (pins unchanged)
 *   D10   WS2812 strip, front                D11   WS2812 strip, back
 *   D7    WS2812 strip, HeartBeat (HB)
 *   D4    COM motion sensor, HIGH = motion   D8    BED motion sensor, LOW = motion
 *   A1    ambient light sensor               A3    TV sense input (pin 17)
 *   SDA/SCL  BME280 temperature/humidity     A0    left open, seeds random()
 *
 * NETWORK
 *   UDP 8472   phone app, binary frames (_rmk_Shared/01_PROTOCOL.md)
 *   UDP 8439   diffuser board, same frame format
 *   UDP 5568   ambilight colour stream from the PC
 *   TCP 23     Telnet console, output is off until the app enables it
 *   HTTP       text banners on the TV, POST to its "HA Notify" app (port 8099)
 *   MQTT/TLS   cloud route for the phone when it is away from home; it is
 *              paused on purpose while an ambilight stream is running
 *
 * MODULES (src/)
 *   Scheduler  cooperative task table           Led       pixels, fades, colours
 *   Tv         TV detection, on/off effects     Motion    motion lighting
 *   Hb         HeartBeat idle effects           Udpraw    ambilight receiver
 *   Lisens     light level, brightness adapt    Bme       climate sensor
 *   AppLink    phone protocol, colour sync      DifLink   diffuser commands
 *   Net        WiFi and NTP clock               Mqtt      cloud link
 *   Eeprom     settings, colours                MqttCred  cloud login
 *   TvNotify   text banners on the TV, tvNotify(), and what triggers them
 *   WifiFx     WiFi connecting effect (COM)     Telnet, Debug, Diag  console, log, reports
 *
 * HOW IT RUNS
 *   There are no interrupts and no threads of our own. loop() polls the
 *   sockets and sensors, then SCHED::Handler() runs every task that is due.
 *   Each effect is a task that draws one frame and returns, so nothing in
 *   loop() may wait. All elapsed-time checks subtract timestamps, which stays
 *   correct when millis() starts again from 0 after about 49.7 days.
 *   A lost WiFi link is retried in the background; only setup() may block.
 *
 * Background: _rmk_docs/00_PLAN.md (rebuild plan).
 */
#include "src/Globals.h"                                              // pin map, constants, state structs and global objects
#include "src/Scheduler.h"                                            // cooperative task scheduler
#include "src/Led.h"                                                  // LED strips: pixels, fades, colours
#include "src/Lisens.h"                                               // ambient light sensor
#include "src/Hb.h"                                                   // HeartBeat strip idle effects
#include "src/Tv.h"                                                   // TV on/off detection and its light effects
#include "src/Motion.h"                                               // motion sensors and motion lighting
#include "src/Eeprom.h"                                               // settings and colours saved in EEPROM
#include "src/Udpraw.h"                                               // ambilight stream receiver
#include "src/Bme.h"                                                  // BME280 temperature and humidity
#include "src/PowerTest.h"                                            // supply stability test
#include "src/Ina.h"                                                  // INA219 supply voltage and current
#include "src/TvNotify.h"                                             // text banners on the TV
#include "src/Net.h"                                                  // WiFi link and NTP clock
#include "src/WifiFx.h"                                               // WiFi connecting effect on the COM LEDs
#include "src/AppLink.h"                                              // phone-app protocol
#include "src/DifLink.h"                                              // link to the aroma diffuser
#include "src/Mqtt.h"                                                 // MQTT cloud link
#include "src/MqttCred.h"                                             // stored MQTT login
#include "src/Telnet.h"                                               // Telnet console
#include "src/Debug.h"                                                // serial/Telnet text output
#include "src/Diag.h"                                                 // diagnostic reports

void setup() {                                                        // runs once after power-on or reset
    Serial.begin(SERIAL_BAUD);                                        // open the USB serial port
    randomSeed(analogRead(A0));                                       // seed random() from electrical noise on the unconnected A0 pin
    delay(2000);   // wait for Serial Monitor

    Debug::log("~ SETUP ~ %s", FW_NAME);                              // announce the boot

    LED::Setup();           // NeoPixel strips + pixel-order shuffle + refresh task; comes first, the WiFi connecting effect needs it
    NET::Setup();           // WiFi connect (blocking, bounded) + first NTP attempt
    NET::RTC_Begin();       // NTP sync (must follow WiFi) - no-op if Setup() already got it
    UDPRAW::UdpSet();       // ambilight UDP socket, port 5568 (see UDPRAW::Setup()'s own WiFi guard)
    UDPRAW::Setup();                                                  // opens the ambilight socket if WiFi is up
    APP::Setup();           // phone UDP socket, port 8472
    DIF::Setup();           // diffuser UDP socket, port 8439 + its two locked tasks
    MQTTCRED::Load();       // cached MQTT user/pass, own EEPROM anchor
    MQTT::Setup();          // HiveMQ Cloud TLS link (parallel to UDP)
    BME::Setup();           // I2C temperature/humidity
    LISENS::Setup();        // analog ambient light sensor
    EE::Read();             // load persisted settings (schema+CRC gated, see Eeprom.cpp)
    LED::LoadLimits();      // maximum-brightness settings that were never set get their default
    EE::SelfTest();         // verify last boot's EEPROM pattern actually survived

    pinMode(MOTION_PIN_COM, INPUT);                                   // COM motion sensor, drives its line itself, HIGH = motion
    pinMode(MOTION_PIN_BED, INPUT_PULLUP);                            // BED motion sensor, pull-up keeps the line defined, LOW = motion

    WIFIFX::Wait(1000);                                               // let the motion sensors settle, the connecting effect keeps moving

    NET::SetModemWait(NET_MODEM_WAIT_MS);                             // from here on a lost modem answer may cost 1 s, not 10 s
    Debug::log("~ LOOP ~");                                           // boot finished
}

// Wraps one loop() phase with a micros()-timed PROFILE::Record() sample -
// see Profile.h. The bracketing micros() calls run unconditionally (cheap:
// 2 calls + a subtraction), Record() itself only actually stores the
// sample while a recording window is armed.
#define PROF(ph, stmt) do { uint32_t __profT0 = micros(); stmt; PROFILE::Record(PROFILE::ph, micros() - __profT0); } while (0) // runs one phase and records how many microseconds it took

void loop() {                                                         // runs forever; nothing in here may wait for long
    TimeNow = millis();                                               // one shared timestamp for this whole pass

    // USB-CDC Serial has no connect callback and plain (bool)Serial turned
    // out not to be a trustworthy one either - live-tested this session:
    // it reads true just from the cable being enumerated, not from a
    // terminal actually having the port open, so a (bool)Serial edge could
    // fire once at boot and never again for the rest of the session
    // (exactly the "banner never shows up" symptom that was reported).
    // Debug::SerialLive() (Debug.cpp) is the real signal instead - a
    // silent ping/pong the FlashConsole Compiler app auto-replies to -
    // and its own false->true edge is what triggers the banner now.
    // SerialLivenessLoop() must run first so SerialLive() reflects this
    // tick's freshest state before anything reads it below.
    PROF(PH_SERIAL_LIVENESS, Debug::SerialLivenessLoop());            // ping the serial console and collect its answers
    static bool wasSerialLive = false;                                // console state on the previous pass
    bool isSerialLive = Debug::SerialLive();                          // is somebody reading the serial console right now?
    if (isSerialLive && !wasSerialLive) {                             // a console has just appeared
        APP::sendWelcomeBanner("SERIAL");                             // greet it with the current status
    }
    wasSerialLive = isSerialLive;                                     // remember for the next pass

    PROF(PH_APP_LOOP, APP::Loop());                                   // read and run commands from the phone (UDP)
    WIFIFX::Tick();                                                   // WiFi connecting effect, also while an ambilight stream runs
    PROF(PH_DIF_LOOP, DIF::Loop());                                   // read answers from the diffuser
    PROF(PH_DIF_TICK_ASYNC, DIF::TickAsyncSend());   // advance any staged diffuser send one non-blocking step
    PROF(PH_SCHED_RUN, SCHED::RunTasks(TimeNow));                     // run every task that is due (animations, polls, saves)

    // UDPRAW::Loop() moved ahead of MQTT::Loop() so State.Status below
    // reflects THIS tick's stream state, not last tick's - see the MQTT
    // suspend comment right below for why the ordering matters here.
    if (LED::State.Enabled) {                                         // the lights are switched on in the app
        PROF(PH_UDPRAW_LOOP, UDPRAW::Loop());                         // show the newest ambilight frame, or end a silent stream
        PROF(PH_TV_STATUS, TV::Status());                             // read the TV sense pin and react to on/off
    }

    // MQTT::Loop() suspended for the entire duration a stream is active -
    // live-measured this session with the loop-phase profiler (Profile.h):
    // MQTT::Loop() alone consumed 62.7% of a 60s window (avg 10.1ms/call,
    // one call up to 30.7ms - PubSubClient's own loop() does blocking TLS
    // socket reads, worse under a weak RSSI), and together with APP::Loop()
    // (one call spiked to 10.3s) left UDPRAW::Loop() - the function that
    // actually drains the ambilight socket - scheduled only 5 times in 60
    // seconds. An earlier attempt this session gated DIF::Loop()+MQTT::Loop()
    // together only AFTER UDPRAW::State.Status was already true and showed
    // no improvement - it couldn't have: reaching that first true requires
    // UDPRAW::Loop() to get a turn at all, which is exactly what MQTT was
    // starving. This version skips MQTT unconditionally for the rest of
    // THIS tick the moment Status is true (checked fresh, right after
    // UDPRAW::Loop() above), so the very tick a stream starts already
    // stops competing for the WiFi link. DIF::Loop() stays ungated - the
    // profiler showed it's cheap (avg ~1.4ms), not a contributor.
    if (!UDPRAW::State.Status && !WIFIFX::Finishing()) {              // no ambilight stream, and no green blinks that a cloud login would freeze
        PROF(PH_MQTT_LOOP, MQTT::Loop());                             // service the cloud link
    }

    if (LED::State.Enabled) {                                         // the lights are switched on in the app
        if (!UDPRAW::State.Status) {                                  // no ambilight stream running
            // TELNET::Loop() (and MOTION/LED refresh below) deliberately
            // skipped while a stream is active - same "nothing non-essential
            // runs while UDPRAW owns the strip" rule the original firmware
            // applied everywhere else (LED::Refresh, MOTION::Status,
            // NET::Check, dual-colour/ambient-mode commands - see 01_
            // PROTOCOL.md's port notes). Telnet didn't exist as a runtime
            // toggle in the original, so it never had a precedent here, but
            // the server's available() being polled unconditionally every
            // single iteration - on a WiFiS3 API already documented
            // elsewhere (Telnet.cpp) as unreliable/slow on this board - is
            // exactly the kind of per-tick cost that rule exists to avoid.
            PROF(PH_TELNET_LOOP, TELNET::Loop());                     // service the Telnet console
            PROF(PH_MOTION_STATUS, MOTION::Status());                 // read the motion sensors and react
            if (LED::ShouldRefresh(TimeNow)) {                        // pixels changed and the frame-rate limit allows a push
                PROF(PH_LED_REFRESH, LED::Refresh(TimeNow));          // send the pixel buffers to the three strips
            }
        }
    } else {                                                          // lights switched off: only the console still needs service
        PROF(PH_TELNET_LOOP, TELNET::Loop());                         // service the Telnet console
    }

    INA::Tick(TimeNow);                                               // read the supply voltage and current once per second
    PWRTEST::Tick(TimeNow);                                           // supply stability test, does nothing unless LEDsTools started it
    TVNOTIFY::Tick(TimeNow);                                          // watch for problems and send the waiting TV banners, one small step per pass

    // Coalesced app colour sync: flush at most one TELEM_COLOR_SYNC frame
    // per FPS period, draining every LED marked dirty since the last flush.
    PROF(PH_APP_COLORSYNC, APP::TickColorSync(TimeNow));              // send changed colours to the phone, at most once per frame

    PROFILE::Tick();                                                  // close the measuring window when it is over
}
