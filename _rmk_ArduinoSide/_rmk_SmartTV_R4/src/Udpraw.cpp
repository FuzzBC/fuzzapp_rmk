/**
 * File:        Udpraw.cpp
 * Description: Ambilight/UDPRAW live-capture stream receiver. Owns the
 *              per-packet UDP drain (Loop(), keeping only the freshest
 *              frame), the direct un-gamma'd write path straight onto
 *              the 30 TV pixels, the smooth-fade ramp for the non-TV
 *              zones toward the stream's averaged colour
 *              (T_UDPRAW_SET_COLOR), and the stream lifecycle
 *              (Init()/End()) that takes over from - and hands back to -
 *              Motion/Ambient Mode/TV ownership of the strip.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Udpraw.h"                                                  // this file's own declarations
#include "Globals.h"                                                 // UDPRAW_UDP, UDPRAW::State, LED::State, TimeNow
#include "Led.h"                                                     // LED:: pixel/zone helpers, TG_BRIGHTNESS, H_writeStripPixel
#include "Lisens.h"                                                  // (transitively required by this module's dependents)
#include "Eeprom.h"                                                  // EE::Get()
#include "Net.h"                                                     // NET::IsConnected(), NET::Connected_Cached(), NET::Date
#include "AppLink.h"                                                 // APP::updStatus/updDeltaColors/termMsgLog, APP::Am
#include "DifLink.h"                                                 // DIF::AutoOn/AutoOff
#include <string.h>                                                  // memset

namespace UDPRAW {                                                   // Ambilight/UDPRAW live-capture stream namespace

// True whenever the non-TV zones (COM/BED/LAMP/HB, pushed via stripBack/
// stripHB) actually need to be re-latched - they only change during the
// one-shot T_UDPRAW_SET_COLOR ramp (or the Init()/End() blank), not on
// every ambilight packet, so Loop() skips those two show() calls whenever
// nothing in them moved since the last push. stripFront (the 30 live TV
// pixels) always shows. Starts true so Init()'s blank always reaches the
// strip on the very first packet of a new stream.
static bool g_nonTvDirty = true;                                     // true when COM/BED/LAMP/HB need a fresh strip.show()

// FPS tracking for the live ambilight stream. Reset on Init()/End() so a
// stream restart doesn't carry over a stale window from before the gap.
static uint32_t g_fpsFrameCount  = 0;                                // frames received within the current 1s window
static uint32_t g_fpsWindowStart = 0;                                // millis() timestamp the current FPS window started

/**
 * Opens UDPRAW_UDP on port 5568 if WiFi is connected. Call once in
 * setup() after WiFi is connected - if not yet connected, UdpSet() is
 * retried by Loop() once the connection comes up (mirrors the other
 * link's Setup()/Loop() split).
 *
 * @returns void — opens the UDPRAW socket if WiFi is connected as a side effect.
 */
void Setup() {                                                       // opens the UDPRAW socket if WiFi is already connected
    if (NET::IsConnected()) {                                         // WiFi already up
        UdpSet();                                                      // open the socket now
    }
}

/**
 * Drains every queued ambilight UDP packet each tick and applies only the
 * newest valid one (LED_TV_NUM*3 bytes) - a backlogged frame is stale by
 * the time it would show, so keeping only the freshest holds perceived
 * latency constant instead of letting it grow with the queue. Maps each
 * RGB triplet straight onto the corresponding TV LED at lux-adjusted
 * brightness. Calls Init() on the first frame after idle, End() if no
 * frame arrives for UDPRAW_CHECK_TIME ms. TestMode _testmode_udpraw
 * simulates a full-white packet. Call every loop() iteration when
 * LED::State.Enabled is true.
 *
 * @returns void — drains queued packets and applies the newest to the TV strip as a side effect.
 */
void Loop() {                                                        // drains queued packets, applies newest to TV strip, tracks FPS
    bool isConnected = NET::Connected_Cached();                       // cached WiFi connectivity state



    bool isSimulated = (TestMode == _testmode_udpraw);                // test mode simulates a full-white packet
    int  packetSize  = 0;                                              // size of the newest valid frame this tick
    bool gotFrame    = false;                                          // whether a valid frame was found this tick

    if (isSimulated) {                                                 // test-mode simulated frame
        packetSize = (LED_TV_NUM * 3);                                  // one RGB triplet per TV pixel
        gotFrame = true;                                              // pretend one full frame arrived
    } else if (isConnected) {                                         // without WiFi there is nothing to read, but the silence timeout below must still run
        int     pending;                                              // size of the packet being looked at
        uint8_t budget = 16;                                          // most packets looked at in one pass, so a flood cannot hold loop() here
        while (budget-- > 0 && (pending = UDPRAW_UDP.parsePacket()) > 0) { // drain the queue, newest frame wins
            if (pending != (LED_TV_NUM * 3)) {                          // wrong size - not a valid ambilight frame
                UDPRAW_UDP.flush();                                     // discard it
                continue;                                                // check for the next one
            }
            UDPRAW_UDP.read(UDPRAW_Buffer, pending);                    // read this frame into the shared buffer
            packetSize = pending;                                       // remember its size
            gotFrame   = true;                                          // mark that we have a valid frame (overwritten by any later one)
        }
    }

    if (!gotFrame) {                                                    // no valid frame arrived this tick
        if (UDPRAW::State.Status && (TimeNow - UDPRAW::State.LastCheck > UDPRAW_CHECK_TIME)) { // stream was active but has gone quiet too long
            End();                                                       // tear down the stream
        }
        return;                                                          // nothing more to do this tick
    }

    if (isSimulated) {                                                  // test-mode simulation
        memset(UDPRAW_Buffer, 255, packetSize);                        // fill the buffer with full-white
    }

    DLOGV_UDPRAW("frame [%d] bytes", packetSize);                      // verbose log of the frame size
    UDPRAW::State.LastCheck = TimeNow;                                  // stamp this as the last time a frame arrived
    if (!UDPRAW::State.Status) Init();                                  // first frame after idle - activate the stream

    g_fpsFrameCount++;                                                  // count this frame toward the FPS window
    if (TimeNow - g_fpsWindowStart >= 1000) {                          // one second has elapsed - compute the FPS
        UDPRAW::State.Fps = (g_fpsWindowStart == 0) ? 0.0f
                           : (g_fpsFrameCount * 1000.0f) / (float)(TimeNow - g_fpsWindowStart); // frames-per-second over the elapsed window
        g_fpsFrameCount  = 0;                                            // reset the frame counter for the next window
        g_fpsWindowStart = TimeNow;                                     // start a new window
        DLOGV_UDPRAW("ambilight fps [%d]", (int)UDPRAW::State.Fps);    // FPS log, verbose-gated (was always-on WRN spam)
    }

    static uint32_t packetCount = 0;                                    // rolling count of frames processed, for the brightness-cache throttle
    if (packetCount++ % 100 == 0 || UDPRAW::State.CachedBrightness == 0) { // refresh the cached brightness every 100 frames, or if never set
        UDPRAW::State.CachedBrightness = LED::getLuxBrightness(EE::Get(EE_UDPRAW_AMBILIGHT_BRIGHTNESS_MAX)); // recompute the lux-adjusted ceiling
    }
    const uint8_t br = UDPRAW::State.CachedBrightness;                  // this frame's brightness ceiling
    uint8_t* buf = UDPRAW_Buffer;                                       // read cursor into the received frame

    uint8_t firstR = 0, firstG = 0, firstB = 0, lastR = 0, lastG = 0, lastB = 0; // first/last pixel colors, for the summary log line
    for (int i = 0; i < LED_TV_NUM; i++) {                              // walk every TV pixel in the frame
        int ledIdx = LED::TV(i);                                        // resolve to a real pixel index

        uint8_t r = min(255U, (uint16_t)0 + ((*buf++ * br) >> 8));      // scale the red channel by the brightness ceiling
        uint8_t g = min(255U, (uint16_t)0 + ((*buf++ * br) >> 8));      // scale the green channel by the brightness ceiling
        uint8_t b = min(255U, (uint16_t)0 + ((*buf++ * br) >> 8));      // scale the blue channel by the brightness ceiling
        LED::H_writeStripPixel(ledIdx, r, g, b);                        // write directly to the strip, bypassing setPixel()/gamma
        if (i == 0) { firstR = r; firstG = g; firstB = b; }             // capture the first pixel for the summary log
        lastR = r; lastG = g; lastB = b;                                 // capture the last pixel for the summary log
    }
    // This raw per-frame write path bypasses LED::setPixel() entirely (by
    // design - it's the un-gamma'd direct stream write), so it gets none of
    // setPixel()'s own DLOGV_LED trace. One summary line per frame here
    // (first/last pixel only, not every one of LED_TV_NUM) is the
    // equivalent visibility without flooding at stream frame rate.
    DLOGV_UDPRAW("wrote [%d] px, first=[%d,%d,%d] last=[%d,%d,%d] br=[%d]", LED_TV_NUM, firstR, firstG, firstB, lastR, lastG, lastB, br); // verbose per-frame summary log

    stripFront.show();                                                  // always push the live TV pixels
    if (g_nonTvDirty) {                                                 // COM/BED/LAMP/HB have changed since the last push
        stripBack.show();                                                // push the back strip
        stripHB.show();                                                  // push the HB strip
        g_nonTvDirty = false;                                            // clear the dirty flag until something changes them again
    }
}

/**
 * Smooth-fade task: steps all COM/BED/LAMP/HB LEDs toward
 * LED::State.StreamColor at LED::State.StreamBrightness (lux-adjusted)
 * using the raw (non-speed-adapted) EE_UDPRAW_BR_CL_INC. Self-terminates
 * once every LED has reached its target. Registered by Init() with a
 * UDPRAW_LED_MOVIE_DELAY start delay.
 *
 * @param taskId Unused, required by the task function signature.
 * @returns void — steps every non-TV LED toward the stream colour as a side effect.
 */
void T_UDPRAW_SET_COLOR(SCHED::TaskId taskId) {                     // fades non-TV zones toward the stream colour
    (void)taskId;                                                      // unused parameter, silence the warning
    bool moving = false;                                               // true while any non-TV LED is still transitioning

    const int targetBr = LED::getLuxBrightness(LED::State.StreamBrightness); // lux-adjusted target brightness
    const int inc = 1 /* was EE_UDPRAW_BR_CL_INC - now dead, see Led.cpp dynamicInc() */; // legacy step arg, now unused
    const uint8_t r = LED::State.StreamColor.r;                        // averaged stream red channel
    const uint8_t g = LED::State.StreamColor.g;                        // averaged stream green channel
    const uint8_t b = LED::State.StreamColor.b;                        // averaged stream blue channel

    for (int i = 0; i < LED_COM_NUM + LED_BED_NUM + LED_LAMP_NUM; i++) { // walk every COM/BED/LAMP LED
        int currentLed;                                                 // this iteration's real pixel index

        if (i < LED_COM_NUM) {                                          // still in the COM zone
            currentLed = LED::COM(i);                                   // resolve within COM
        } else if (i < LED_COM_NUM + LED_BED_NUM) {                     // now in the BED zone
            currentLed = LED::BED(i - LED_COM_NUM);                     // resolve within BED
        } else {                                                         // now in the LAMP zone
            currentLed = LED::LAMP(i - LED_COM_NUM - LED_BED_NUM);      // resolve within LAMP
        }

        if (LED::TG_BRIGHTNESS(currentLed, targetBr, inc, false)) {    // step brightness toward the target
            // Gamma applies here same as any other effect - this is steering
            // toward an averaged StreamColor, not writing raw per-pixel
            // stream data (that path is UDPRAW::Loop()'s direct
            // H_writeStripPixel() call, which never goes through setPixel()
            // at all - see Led.h's doc comment on applyGamma).
            LED::setPixel(currentLed, r, g, b, LED::State.CurrentBrightness[currentLed], false); // paint at the current stepped brightness
            moving = true;                                              // still transitioning
        }
    }

    for (int i = 0; i < LED_HB_NUM; i++) {                              // walk every virtual HB pixel
        int hIdx = LED::HB(i);                                          // resolve to a real pixel index

        if (LED::TG_BRIGHTNESS(hIdx, targetBr, inc, false)) {          // step brightness toward the target
            LED::setPixel(hIdx, r, g, b, LED::State.CurrentBrightness[hIdx], false); // paint at the current stepped brightness
            moving = true;                                              // still transitioning
        }
    }

    if (moving) {                                                       // something moved this tick
        g_nonTvDirty = true;                                            // mark the non-TV strips as needing a fresh show()
    } else {                                                             // every non-TV LED has reached its target
        DLOGV_UDPRAW("T_UDPRAW_SET_COLOR settled at rgb=[%d,%d,%d] br=[%d]", r, g, b, targetBr); // verbose log of completion
        APP::updDeltaColors();                                          // push the final colors to the app
        SCHED::KillAllUnlocked();                                       // clear any stray unlocked tasks (this task included)
    }
}

/**
 * Deactivates UDPRAW streaming. Resets UDPRAW::State.Status and clears
 * all LEDs.
 *
 * @param handover true (default, real stream timeout via Loop()): clears
 *                 TV::State.Status and re-arms motion - the stream
 *                 ending implies the TV went quiet. false (explicit test
 *                 teardown): leaves TV::State.Status untouched and only
 *                 re-arms motion when nothing else already owns the
 *                 strip, then force-kills the ramp task and blanks the
 *                 strip last, after every other call in this function
 *                 that could otherwise re-arm a fresh transition on its
 *                 way out.
 * @returns void — deactivates streaming, clears LEDs, restores motion/TV as a side effect.
 */
void End(bool handover) {                                            // deactivates streaming, clears LEDs, restores motion/TV
    DLOG_UDPRAW("stream ending, handover=[%d], ran [%.1f] fps", (int)handover, UDPRAW::State.Fps); // log the teardown

    if (handover) {                                                    // real stream timeout - the TV itself has gone quiet
        TV::State.Status     = false;                                   // clear the TV-on state
        MOTION::State.Status = motON;                                   // re-arm motion detection
    } else if (!TV::State.Status && !APP::Am.Status) {                 // explicit test teardown - only re-arm if nothing else owns the strip
        MOTION::State.Status = motON;                                   // re-arm motion detection
    }

    UDPRAW::State.Status = false;                                      // mark the stream as inactive
    UDPRAW::State.CachedBrightness = 0;                                 // clear the cached brightness (forces a fresh read next time)
    UDPRAW::State.Fps = 0.0f;                                          // reset the FPS reading

    LED::setAll(0, 0, 0, 0);                                            // blank every LED

    APP::updStatus("UDPRAW::End");                                     // push the status change to the app
    APP::updDeltaColors();                                              // push the (now-black) colors to the app

    DIF::AutoOff();                                                     // shut the diffuser off if no other source is active

    if (!handover) {                                                    // explicit test teardown
        LED::ForceOffAndKillTasks("UDPRAW_End");                        // force-kill the ramp task and blank the strip last
    }
}

/**
 * Activates UDPRAW streaming on the first valid packet: records
 * UDPRAW::State.InitTime, disables MOTION/AM, clears all LEDs, syncs the
 * app, and launches T_UDPRAW_SET_COLOR after UDPRAW_LED_MOVIE_DELAY ms.
 * Called internally by Loop() only.
 *
 * @returns void — activates streaming and launches the fade ramp as a side effect.
 */
void Init() {                                                        // activates streaming on first packet, disables motion/AM
    DLOG_UDPRAW("stream starting");                                     // log the activation
    PROFILE::Arm(PROFILE::REASON_UDPRAW);                               // arm a timing-profiler window for this stream
    UDPRAW::State.InitTime[_HH] = NET::Date.time[_HH];                 // stamp the activation time - hour
    UDPRAW::State.InitTime[_MI] = NET::Date.time[_MI];                 // stamp the activation time - minute
    UDPRAW::State.InitTime[_SS] = NET::Date.time[_SS];                 // stamp the activation time - second
    UDPRAW::State.InitTime[_DD] = NET::Date.time[_DD];                 // stamp the activation time - day
    UDPRAW::State.InitTime[_MM] = NET::Date.time[_MM];                 // stamp the activation time - month
    UDPRAW::State.InitTime[_YY] = NET::Date.time[_YY];                 // stamp the activation time - year

    UDPRAW::State.Status = true;                                        // mark the stream as active
    UDPRAW::State.CachedBrightness = LED::getLuxBrightness(EE::Get(EE_UDPRAW_AMBILIGHT_BRIGHTNESS_MAX)); // seed the brightness cache
    g_nonTvDirty = true;                                                // force the non-TV strips to show() on the very first packet

    g_fpsFrameCount  = 0;                                               // reset the FPS frame counter
    g_fpsWindowStart = TimeNow;                                        // start a fresh FPS window
    UDPRAW::State.Fps = 0.0f;                                          // reset the FPS reading

    MOTION::State.Status = motOFF;                                     // suspend motion detection while streaming
    APP::Am.Status = false;                                             // clear ambient mode - the stream takes precedence

    LED::setAll(0, 0, 0, 0);                                            // blank every LED before the fade-in ramp starts

    APP::updStatus("UDPRAW::Init");                                    // push the status change to the app
    APP::updDeltaColors();                                              // push the (now-black) colors to the app

    DIF_Colorx udprawColor = { LED::State.StreamColor.r, LED::State.StreamColor.g, LED::State.StreamColor.b, // stream colour for both halves
                               LED::State.StreamColor.r, LED::State.StreamColor.g, LED::State.StreamColor.b }; // stage the averaged stream colour for the diffuser
    DIF::AutoOn(EE_DIF_MODE_UDPRAW, &udprawColor);                     // trigger the diffuser's ambilight-source auto-on

    SCHED::KillAllUnlocked();                                           // clear any stray unlocked tasks
    SCHED::AddTask("UDPRAW_Init", "T_UDPRAW_SET_COLOR", T_UDPRAW_SET_COLOR, SCHED::Unit::MS,
                  SMOOTH_CHANGE_TICK_MS, UDPRAW_LED_MOVIE_DELAY, false); // register the non-TV fade-in ramp task
}

/**
 * (Re-)opens the UDPRAW UDP socket on port 5568. Call after any WiFi
 * reconnect to re-bind the port; also called by Setup() on first init.
 *
 * @returns void — (re)opens the UDPRAW UDP socket as a side effect.
 */
void UdpSet() {                                                      // opens the UDPRAW UDP socket on port 5568
    UDPRAW_UDP.begin(5568);                                             // bind the socket
}

/**
 * DIAG_HEALTH CAT_UDPRAW - logs this module's full state: config and the
 * currently-active stream's state (or the last-known state if idle).
 *
 * @returns void — logs the UDPRAW diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "==== UDPRAW  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Silence timeout [%d] ms movie delay [%d] ms", UDPRAW_CHECK_TIME, UDPRAW_LED_MOVIE_DELAY); // report silence timeout, movie delay
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Buffer [%d] bytes", UDPRAW_BuffSize); // report buffer
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Brightness max [%d]", EE::Get(EE_UDPRAW_AMBILIGHT_BRIGHTNESS_MAX)); // report brightness max

    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "==== UDPRAW  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Status [%s]", UDPRAW::State.Status ? "ON" : "OFF"); // report status
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Last frame [%lu] ms ago cached brightness [%d] fps [%.1f]", // report last frame, cached brightness, frame rate
        TimeNow - UDPRAW::State.LastCheck, UDPRAW::State.CachedBrightness, UDPRAW::State.Fps);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Started [%s%d:%s%d:%s%d] [%s%d-%s%d-%d]", // report when the current or last stream started
        TIMEFIELD(UDPRAW::State.InitTime, _HH), TIMEFIELD(UDPRAW::State.InitTime, _MI), TIMEFIELD(UDPRAW::State.InitTime, _SS),
        TIMEFIELD(UDPRAW::State.InitTime, _DD), TIMEFIELD(UDPRAW::State.InitTime, _MM), UDPRAW::State.InitTime[_YY] + 2000);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_UDPRAW, "UDPRAW", __func__, "Stream colour [%d,%d,%d] brightness [%d]", // report stream colour, brightness
        LED::State.StreamColor.r, LED::State.StreamColor.g, LED::State.StreamColor.b, LED::State.StreamBrightness);
}

} // namespace UDPRAW
