/**
 * File:        Led.cpp
 * Description: Core LED rendering/animation engine, shared by every
 *              other module (Tv/Motion/Hb/Udpraw/Lisens/AppLink). Owns
 *              the three NeoPixel strip objects and the FPS-limited
 *              refresh cycle, the per-zone logical-to-physical index
 *              mappers, the distance-proportional step primitives
 *              (dynamicInc/TG_Step/TG_BRIGHTNESS/TG_COLOR family) every
 *              animation in the firmware funnels through, the
 *              ceiling-preserving gamma correction pipeline
 *              (setPixel()), lux compensation, random/harmonious colour
 *              generation, and the shared transition tasks
 *              (T_SMOOTH_CHANGE/T_DUAL_COLOR/T_SHAKE_DUAL_COLOR/
 *              T_AMBIENT_MODE_ON/T_LEDS_TO_OFF/T_LUX_BR_CHANGE).
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Led.h"                                                     // this file's own declarations
#include "Globals.h"                                                 // LED::State, stripFront/Back/HB, shared board state
#include "Scheduler.h"                                                // SCHED::TaskId/Scratch, task registration
#include "Lisens.h"                                                   // LISENS::State, LISENS::ResetTime()
#include "Eeprom.h"                                                   // EE::Get/Set/WriteTime, EE::MarkColorChanged etc.
#include "AppLink.h"                                                  // APP::updDeltaColors/updStatus/updColors_Force, APP::State
#include "DifLink.h"                                                  // DIF::AutoOff()
#include "Hb.h"                                                       // HB::EndTask/StartEffect
#include "Motion.h"                                                   // MOTION::State
#include "Tv.h"                                                       // TV::State
#include "Debug.h"                                                    // DLOG_LED/DLOGV_LED macros
#include <string.h>                                                   // strcmp (Debug())
#include <stdio.h>                                                    // snprintf (Debug())

namespace LED {                                                      // core LED rendering/animation engine namespace

/* -- Setup / Refresh --------------------------------------------------- */

/**
 * Initializes all three NeoPixel strips, blanks every pixel, shuffles
 * the pixel-order arrays used by sequence effects, and registers the
 * periodic refresh task. Call once in setup().
 *
 * @returns void — initializes the LED subsystem as a side effect.
 */
void Setup() {                                                       // inits strips, shuffles pixel order arrays, schedules refresh
    stripFront.begin();                                                // initialize the front strip driver
    stripBack.begin();                                                 // initialize the back strip driver
    stripHB.begin();                                                   // initialize the HB strip driver
    stripFront.show();                                                 // push the (blank) initial state
    stripBack.show();                                                  // push the (blank) initial state
    stripHB.show();                                                    // push the (blank) initial state

    setAll(0, 0, 0, 0);                                                // explicitly blank every logical LED too

    for (int i = 0; i < LED_NUM - LED_HB_NUM_FAKE; i++) LED::State.PixelOrder[i]   = i; // seed the main pixel order, identity mapping
    for (int i = 0; i < LED_HB_NUM;               i++) LED::State.HeartbeatOrder[i] = i; // seed the HB pixel order, identity mapping

    shuffleArray(LED::State.PixelOrder,   LED_NUM - LED_HB_NUM_FAKE);  // shuffle the main pixel order
    shuffleArray(LED::State.HeartbeatOrder, LED_HB_NUM);                // shuffle the HB pixel order

    SCHED::AddTask("LED_Setup", "LED_Refresh", Refresh, SCHED::Unit::MS, LED_REFRESH_TIME, 0, true); // register the periodic refresh task
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", "Setup", "strips ready, TV:%d COM:%d UCOM:%d BED:%d LAMP:%d HB:%d total:%d",
        LED_TV_NUM, LED_COM_NUM, LED_UCOM_NUM, LED_BED_NUM, LED_LAMP_NUM, LED_HB_NUM, LED_NUM_TOTAL); // log the strip layout
}

/**
 * Hardware push overload - immediately shows all strips and updates the
 * refresh bookkeeping.
 *
 * @param now Current TimeNow snapshot.
 * @returns void — pushes all strips to hardware as a side effect.
 */
void Refresh(uint32_t now) {                                        // hardware push overload, shows all strips immediately
    DLOGV_LED("push strip at [%lu] ms", (unsigned long)now);           // verbose log of the push
    stripFront.show();                                                 // push the front strip
    stripBack.show();                                                  // push the back strip
    stripHB.show();                                                    // push the HB strip
    LED::State.NeedsUpdate = false;                                    // clear the pending-update flag
    LED::State.LastUpdateTime = now;                                   // stamp the last update time
    LED::State.LastRefreshTime = now;                                  // stamp the last refresh time
}

/**
 * Scheduled refresh task - defers to Show() (flag-only) unless UDPRAW
 * owns the strip or the refresh interval hasn't elapsed yet.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — may flag a pending refresh as a side effect.
 */
void Refresh(SCHED::TaskId taskId) {                                 // scheduled refresh, gated by FPS/UDPRAW
    (void)taskId;                                                      // unused parameter, silence the warning
    if (UDPRAW::State.Status) return;                                  // ambilight drives its own show() calls directly
    if (TimeNow - LED::State.LastRefreshTime < LED_REFRESH_TIME) return; // refreshed recently enough (rollover-safe)
    Show();                                                             // flag a pending refresh
}

/**
 * Flags NeedsUpdate so the next refresh cycle pushes the strip to hardware.
 *
 * @returns void — sets LED::State.NeedsUpdate as a side effect.
 */
void Show() {                                                        // flags NeedsUpdate for the next refresh cycle
    LED::State.NeedsUpdate = true;                                     // arm the pending-update flag
}

/**
 * Immediately pushes all strips to hardware and updates the refresh
 * bookkeeping, bypassing the FPS-limited Show()/Refresh() coalescing.
 *
 * @returns void — pushes all strips to hardware as a side effect.
 */
static inline void ForceShow() {                                    // immediately pushes all strips to hardware
    stripFront.show();                                                 // push the front strip
    stripBack.show();                                                  // push the back strip
    stripHB.show();                                                    // push the HB strip
    LED::State.NeedsUpdate = false;                                    // clear the pending-update flag
    LED::State.LastUpdateTime = TimeNow;                                // stamp the last update time
    LED::State.LastRefreshTime = TimeNow;                               // stamp the last refresh time
}

/**
 * Shared final step for "stop actively driving the strip": clear every
 * pending ramp target, blank the buffer, kill every non-locked task, then
 * force an immediate hardware push - this exact ordering was the subject
 * of six separate bugfix cycles in production before converging here.
 *
 * @param killTag Caller identity string, for the log line only.
 * @returns void — clears targets, blanks the strip, kills tasks, and force-shows as a side effect.
 */
void ForceOffAndKillTasks(const char *killTag) {                   // clears targets, blanks buffer, kills tasks, force-shows
    (void)killTag;                                                     // used only in the log line below
    DLOG_LED("force-off requested by [%s]", killTag ? killTag : "?"); // log the request
    for (int i = 0; i < LED_NUM_TOTAL; i++) {                          // walk every physical pixel
        LED::State.TargetColor[i] = CRGB(0, 0, 0);                     // clear its pending animation target
    }
    LED::setAll(0, 0, 0, 0);                                           // blank every logical LED
    SCHED::KillAllUnlocked();                                          // kill every non-locked (animation) task
    LED::ForceShow();                                                  // force an immediate hardware push
}

/* -- Zone index helpers ------------------------------------------------ */

/**
 * Maps a TV-zone-relative index to its global LED index, clamped to the last TV pixel.
 *
 * @param i Zone-relative index, 0..LED_TV_NUM-1.
 * @returns The corresponding global LED index.
 */
uint16_t TV(uint8_t i) {                                            // maps a TV zone-relative index to a global LED index
    if (i >= LED_TV_NUM) return LED_START_I_TV + (LED_TV_NUM - 1);    // clamp out-of-range to the last TV pixel
    return LED_START_I_TV + i;                                        // direct offset within the TV zone
}
/**
 * Maps a COM-zone-relative index to its global LED index, clamped to the last COM pixel.
 *
 * @param i Zone-relative index, 0..LED_COM_NUM-1.
 * @returns The corresponding global LED index.
 */
uint16_t COM(uint8_t i) {                                           // maps a COM zone-relative index to a global LED index
    if (i >= LED_COM_NUM) return LED_START_I_COM + (LED_COM_NUM - 1); // clamp out-of-range to the last COM pixel
    return LED_START_I_COM + i;                                       // direct offset within the COM zone
}
/**
 * Maps a UCOM-zone-relative index to its global LED index, reversed
 * (dual-colour context: index 0 is the rightmost/last physical UCOM pixel).
 *
 * @param i Zone-relative index, 0..LED_UCOM_NUM-1.
 * @returns The corresponding global LED index.
 */
uint16_t UCOM(uint8_t i) {                                          // maps a UCOM zone-relative index to a global LED index, reversed
    if (i >= LED_UCOM_NUM) return LED_START_I_UCOM;                    // clamp out-of-range to the first UCOM pixel
    return LED_START_I_UCOM + (LED_UCOM_NUM - 1u - i);                // reversed offset within the UCOM zone
}
/**
 * Maps a BED-zone-relative index to its global LED index, clamped to the last BED pixel.
 *
 * @param i Zone-relative index, 0..LED_BED_NUM-1.
 * @returns The corresponding global LED index.
 */
uint16_t BED(uint8_t i) {                                           // maps a BED zone-relative index to a global LED index
    if (i >= LED_BED_NUM) return LED_START_I_BED + (LED_BED_NUM - 1); // clamp out-of-range to the last BED pixel
    return LED_START_I_BED + i;                                        // direct offset within the BED zone
}
/**
 * Maps a LAMP-zone-relative index to its global LED index, clamped to the last LAMP pixel.
 *
 * @param i Zone-relative index, 0..LED_LAMP_NUM-1.
 * @returns The corresponding global LED index.
 */
uint16_t LAMP(uint8_t i) {                                          // maps a LAMP zone-relative index to a global LED index
    if (i >= LED_LAMP_NUM) return LED_START_I_LAMP + (LED_LAMP_NUM - 1); // clamp out-of-range to the last LAMP pixel
    return LED_START_I_LAMP + i;                                       // direct offset within the LAMP zone
}
/**
 * Maps an HB-zone-relative index to its global LED index, clamped to the last HB pixel.
 *
 * @param i Zone-relative index, 0..LED_HB_NUM-1.
 * @returns The corresponding global LED index.
 */
uint16_t HB(uint16_t i) {                                           // maps an HB zone-relative index to a global LED index
    if (i >= LED_HB_NUM) return LED_START_I_HB + (LED_HB_NUM - 1);    // clamp out-of-range to the last HB pixel
    return LED_START_I_HB + i;                                         // direct offset within the HB zone
}
/**
 * Reports whether a global LED index falls within the HB zone.
 *
 * @param l Global LED index.
 * @returns true if global index is in HB range.
 */
bool IsHB(int l) { return (l >= LED_START_I_HB); }                 // reports whether a global index is in HB range
/**
 * Reports whether a given LED index is currently selected by the app.
 *
 * @param l Logical LED index.
 * @returns true if given LED index is currently selected.
 */
bool IsSelected(int l) {                                            // reports whether a given LED index is currently selected
    if (l < 0 || l >= LED_NUM) return false;                          // not a logical LED
    return BIT_TEST(LED::State.Selected, l);                          // test the selection bit
}

/**
 * Returns the pixel count for a motion zone id (0=BED, 1=COM, else HB).
 *
 * @param z Motion zone id.
 * @returns Pixel count for that zone.
 */
int MotionZoneCount(int z) {                                        // returns pixel count for a motion zone id
    return (z == 0) ? LED_BED_NUM : (z == 1 ? LED_COM_NUM : LED_HB_NUM); // BED, COM, or HB zone count
}
/**
 * Maps a motion zone id + zone-relative index to a global LED index.
 *
 * @param z Motion zone id (0=BED, 1=COM, else HB).
 * @param i Zone-relative index.
 * @returns The corresponding global LED index.
 */
uint16_t MotionZonePixel(int z, uint16_t i) {                      // maps motion zone+index to a global LED index
    return (z == 0) ? BED((uint8_t)i) : (z == 1 ? COM((uint8_t)i) : HB(i)); // resolve via the matching zone mapper
}

/* -- Core pixel operations ------------------------------------------------ */

// Manual colour/brightness changes (LED_SET_COLOR/LED_SET_BRIGHTNESS ->
// T_SMOOTH_CHANGE) used to fade at a FIXED step size per tick
// (EE_TV_ON_BR_CL_INC), so a small tweak and a full 0-255 swing took the
// same per-tick amount - meaning either small changes felt sluggish
// (waiting many ticks for a 1-unit-per-tick fade) or big changes felt
// laggy (same reasoning, just more ticks needed), and the "right" value
// depended on manually tuning that EE setting for whatever kind of change
// was most common. dynamicInc() replaces that: the step size scales with
// however far THIS particular change actually has to travel, so any
// distance converges in roughly the same number of ticks -
// SMOOTH_CHANGE_TICKS - giving a consistent, distance-independent
// duration for every fade, small or large, with no setting to tune.
//
// SMOOTH_CHANGE_TICK_MS (AppLink.cpp) is only the task's requested
// interval, not a guarantee - the scheduler can't run a tick faster than
// the rest of loop() cycles (WiFi/MQTT/other module Check() calls all
// share the same single loop). Live-measured real tick spacing varied
// 90-180ms run to run under test load (not the requested 15ms) - a
// smaller fixed tick count keeps total duration in a reasonable range
// even at the slower end of that, converging proportionally faster
// under heavier load too instead of silently taking several extra
// seconds like the original EE-setting-derived value did (measured
// ~2.4s for a full 0-255 swing at TICKS=27 - the scheduler simply
// couldn't service that many ticks fast enough).
static const int SMOOTH_CHANGE_TICKS = 3;                          // target number of ticks a fade should take to converge (was 4 - ~25% faster per user feedback that effects felt slow)

/**
 * Computes a proportional step size for a fade that needs to travel a
 * given distance, so the fade converges in roughly SMOOTH_CHANGE_TICKS
 * ticks regardless of how far it has to go.
 *
 * @param distance Remaining distance to travel.
 * @returns The step size for this tick, clamped to [1, 255].
 */
static inline uint8_t dynamicInc(int distance) {                   // computes a proportional step size from remaining distance
    if (distance <= 0) return 1;                                       // nothing to travel - minimum step
    int inc = (distance + SMOOTH_CHANGE_TICKS - 1) / SMOOTH_CHANGE_TICKS;   // ceil
    return (uint8_t)((inc < 1) ? 1 : (inc > 255 ? 255 : inc));         // clamp into a valid byte step
}

/**
 * Steps one byte value toward a target by a fixed increment, snapping to
 * the target on the final step.
 *
 * @param current Value to step, modified in place.
 * @param target  Target value.
 * @param inc     Maximum step size this call.
 * @returns true if the value actually moved.
 */
bool TG_Step(uint8_t &current, uint8_t target, uint8_t inc) {      // steps one byte value toward target by inc
    if (current == target) return false;                              // already there
    int diff = target - current;                                       // remaining signed distance
    if (abs(diff) <= inc) current = target;                            // final step - snap exactly to target
    else                  current += (diff > 0) ? inc : -(int)inc;    // otherwise step by inc in the right direction
    return true;                                                        // it moved this call
}

/**
 * Steps all three channels of `cur` toward (r,g,b) together, proportional
 * to each channel's own remaining distance, instead of TG_Step()'s fixed
 * `inc` per channel independently. Fixes a real visible artifact: with a
 * fixed per-channel step, a channel with a smaller distance to travel
 * reaches ITS target long before the dominant channel does and then just
 * sits there - e.g. fading toward orange (255,165,0) from black, green
 * hits 165 while red is still climbing from 0, so for several ticks the
 * strip shows a colour that isn't anywhere on the black->orange line at
 * all (too green/yellow).
 *
 * No persistent remainder is carried between calls (CRGB has no spare
 * state for it), but none is needed: `maxDist` is recomputed fresh every
 * call from the CURRENT remaining distances, and the dominant channel
 * (the one defining maxDist) always moves by exactly `inc`, so maxDist
 * strictly shrinks every tick it's called. A smaller channel whose
 * rounded step is 0 this tick simply doesn't move yet - its distance
 * stays fixed while maxDist keeps shrinking around it, so its own
 * fraction-of-maxDist grows tick over tick until it naturally rounds up
 * and starts moving too. This is the same self-correcting property a
 * Bresenham line draw relies on, just derived from live state instead of
 * a stored error term. (An earlier version of this forced a minimum
 * +-1 step whenever the true fraction rounded to 0 - that seemed like a
 * safety net but actually defeated the whole fix: it made every nonzero
 * channel move every tick again, same as the bug this replaces.)
 * Verified by simulation against 20000 random start/target/inc
 * combinations: always converges, never overshoots (relies on C++'s
 * truncating integer division - a floor-division port of this logic
 * would round differently for negative diffs and does overshoot).
 *
 * `callerInc` is accepted but ignored - kept only so this stays a
 * drop-in replacement for TG_COLOR()/TG_TEMPCOLOR()'s existing
 * signatures, which ~90 call sites across Tv.cpp/Motion.cpp/Hb.cpp still
 * pass an EE-setting-derived value into. Rewriting every one of those to
 * stop computing a value this function no longer uses wasn't worth the
 * blast radius for what's a purely internal implementation swap - see
 * dynamicInc()'s comment for what actually governs the step size now.
 *
 * @param cur       Colour to step, modified in place.
 * @param r         Target red channel.
 * @param g         Target green channel.
 * @param b         Target blue channel.
 * @param callerInc Accepted but ignored, kept for signature compatibility.
 * @returns true if any channel actually moved.
 */
static bool stepColorProportional(CRGB &cur, int r, int g, int b, int callerInc) { // steps RGB proportionally toward target, no colour drift
    (void)callerInc;                                                    // ignored, kept for signature compatibility

    int dr = r - cur.r, dg = g - cur.g, db = b - cur.b;                // remaining signed distance per channel
    if (dr == 0 && dg == 0 && db == 0) return false;                   // already at the target

    int adr = abs(dr), adg = abs(dg), adb = abs(db);                   // unsigned distance per channel
    int maxDist = adr;                                                   // the dominant (longest-travel) channel's distance
    if (adg > maxDist) maxDist = adg;                                    // check green
    if (adb > maxDist) maxDist = adb;                                    // check blue
    const int inc = dynamicInc(maxDist);                                 // step size derived from the dominant channel's distance

    if (maxDist <= inc) {                                                // final tick - everyone arrives together
        // Final tick - snap every channel to target together, not one at a
        // time, so the last step itself can't introduce a mismatch.
        cur.r = (uint8_t)r; cur.g = (uint8_t)g; cur.b = (uint8_t)b;      // snap all three channels exactly to target
        return true;                                                      // it moved this call
    }

    if (dr != 0) cur.r = (uint8_t)(cur.r + (dr * inc + (dr > 0 ? maxDist / 2 : -(maxDist / 2))) / maxDist); // step red proportionally, rounded
    if (dg != 0) cur.g = (uint8_t)(cur.g + (dg * inc + (dg > 0 ? maxDist / 2 : -(maxDist / 2))) / maxDist); // step green proportionally, rounded
    if (db != 0) cur.b = (uint8_t)(cur.b + (db * inc + (db > 0 ? maxDist / 2 : -(maxDist / 2))) / maxDist); // step blue proportionally, rounded
    return true;                                                          // it moved this call
}

/**
 * Writes raw RGB directly to the correct physical strip buffer (no
 * gamma, no state tracking - the bare hardware write primitive).
 *
 * @param gIdx Global LED index.
 * @param r    Red channel.
 * @param g    Green channel.
 * @param b    Blue channel.
 * @returns void — writes to the matching strip buffer as a side effect.
 */
void H_writeStripPixel(int gIdx, uint8_t r, uint8_t g, uint8_t b) { // writes raw RGB to the correct physical strip buffer
    if (gIdx < (LED_START_I_UCOM + LED_UCOM_NUM)) {                    // TV/COM/UCOM zones live on the front strip
        stripFront.setPixelColor(gIdx, stripFront.Color(r, g, b));     // write to the front strip
    } else if (gIdx < LED_START_I_HB) {                                 // BED/LAMP zones live on the back strip
        stripBack.setPixelColor(gIdx - LED_START_I_BED, stripBack.Color(r, g, b)); // write to the back strip, offset-adjusted
    } else {                                                             // HB zone lives on its own dedicated strip
        stripHB.setPixelColor(gIdx - LED_START_I_HB, stripHB.Color(r, g, b)); // write to the HB strip, offset-adjusted
    }
}

/**
 * Reads raw RGB directly from the correct physical strip buffer.
 *
 * @param gIdx Global LED index.
 * @returns The pixel's current raw colour.
 */
CRGB H_readStripPixel(int gIdx) {                                   // reads raw RGB from the correct physical strip buffer
    uint32_t c;                                                         // packed colour read from the strip
    if (gIdx < (LED_START_I_UCOM + LED_UCOM_NUM)) c = stripFront.getPixelColor(gIdx); // read from the front strip
    else if (gIdx < LED_START_I_HB)               c = stripBack.getPixelColor(gIdx - LED_START_I_BED); // read from the back strip, offset-adjusted
    else                                          c = stripHB.getPixelColor(gIdx - LED_START_I_HB); // read from the HB strip, offset-adjusted
    return CRGB((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c);   // unpack into a CRGB struct
}

/* Gamma=1.3 table, 0-255 in, 0-255 out. PROGMEM (flash, not RAM) - RAM
   here is already tight (71% used per the build report), and this
   table's first attempt was a runtime-computed RAM array specifically to
   avoid hand-transcription errors, but a 256-byte static RAM addition
   pushed .stack_dummy into .heap at link time. Hand-typing has its own
   real risk though: an earlier attempt shipped with only 252 entries
   (missing the last 4, silently zero-filled by the compiler), which put
   the near-white/near-max-brightness end of every colour through a
   broken 0 instead of the correct near-255 value - i.e. full-brightness
   colours gamma-mapped to black. This table is generated by a script
   (round((i/255)^1.3 * 255) for i in 0..255) and its output pasted in
   verified, not hand-typed - gets the correctness of the formula without
   the RAM cost.

   Was 2.8 (the standard Adafruit_NeoPixel::gamma8() curve) until it was
   re-projected onto LED_BRIGHTNESS_MAX (100 output levels, shared by
   both the main strip and HB, instead of 256 - see applyGammaScaled()
   below) - a 2.8
   curve is steep enough that its near-zero derivative near black, once
   compressed onto a ~100-level output range, left the bottom ~20+
   brightness-dial steps all rounding to the exact same output value (a
   visible "dead zone" where the dial did nothing). 1.3 is gentle enough
   that the worst-case run of identical outputs is only 3 steps
   (mathematically some run is unavoidable: 101 dial positions can't all
   map to 101 distinct outputs while still following a curved, non-linear
   shape - only a straight line achieves zero repeats, which would drop
   the perceptual low-light shaping entirely), while still meaningfully
   softening the low end vs. a flat linear response. */
static const uint8_t GAMMA8[256] PROGMEM = {                        // precomputed gamma=1.3 lookup table, 0-255 in/out
    0,   0,   0,   1,   1,   2,   2,   2,   3,   3,   4,   4,   5,   5,   6,   6, // corrected values for inputs 0-15
    7,   8,   8,   9,   9,  10,  11,  11,  12,  12,  13,  14,  14,  15,  16,  16, // corrected values for inputs 16-31
   17,  18,  19,  19,  20,  21,  21,  22,  23,  24,  24,  25,  26,  27,  28,  28, // corrected values for inputs 32-47
   29,  30,  31,  31,  32,  33,  34,  35,  36,  36,  37,  38,  39,  40,  41,  41, // corrected values for inputs 48-63
   42,  43,  44,  45,  46,  47,  47,  48,  49,  50,  51,  52,  53,  54,  55,  56, // corrected values for inputs 64-79
   57,  57,  58,  59,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  71, // corrected values for inputs 80-95
   72,  73,  74,  75,  76,  76,  77,  78,  79,  80,  81,  82,  83,  84,  85,  86, // corrected values for inputs 96-111
   88,  89,  90,  91,  92,  93,  94,  95,  96,  97,  98,  99, 100, 101, 102, 103, // corrected values for inputs 112-127
  104, 105, 106, 107, 108, 109, 110, 112, 113, 114, 115, 116, 117, 118, 119, 120, // corrected values for inputs 128-143
  121, 122, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 135, 136, 137, 138, // corrected values for inputs 144-159
  139, 140, 141, 143, 144, 145, 146, 147, 148, 149, 151, 152, 153, 154, 155, 156, // corrected values for inputs 160-175
  157, 159, 160, 161, 162, 163, 164, 166, 167, 168, 169, 170, 172, 173, 174, 175, // corrected values for inputs 176-191
  176, 178, 179, 180, 181, 182, 184, 185, 186, 187, 188, 190, 191, 192, 193, 194, // corrected values for inputs 192-207
  196, 197, 198, 199, 201, 202, 203, 204, 206, 207, 208, 209, 210, 212, 213, 214, // corrected values for inputs 208-223
  215, 217, 218, 219, 220, 222, 223, 224, 226, 227, 228, 229, 231, 232, 233, 234, // corrected values for inputs 224-239
  236, 237, 238, 240, 241, 242, 243, 245, 246, 247, 249, 250, 251, 252, 254, 255, // corrected values for inputs 240-255
};

/* Re-projects the gamma curve onto [0, brMax] instead of [0, 255], so
   v == brMax always maps back to exactly brMax - today's maximum-
   brightness output (LED_BRIGHTNESS_MAX=100, shared by the main strip
   and HB) is provably unchanged, only the shape between 0 and brMax is
   corrected. */
/**
 * Applies the gamma curve re-projected onto a smaller brightness ceiling,
 * so the maximum output always maps back to exactly brMax.
 *
 * @param v     Input value, 0..brMax.
 * @param brMax Brightness ceiling to project the curve onto.
 * @returns The gamma-corrected value, never 0 for a nonzero input.
 */
static inline uint8_t applyGammaScaled(uint8_t v, uint8_t brMax) { // applies the gamma curve re-projected onto brMax
    if (v == 0 || brMax == 0) return v;                                // zero stays zero, no ceiling means nothing to scale
    uint8_t g = pgm_read_byte(&GAMMA8[(uint16_t)v * 255 / brMax]);    // look up the gamma value at the re-projected input
    // Round instead of truncate, and never let a nonzero input collapse to
    // a fully-off channel - re-projecting the 0-255 gamma curve onto a
    // small brMax (100) means most low-end GAMMA8 entries are 0 or 1,
    // and floor(g*brMax/255) was quantizing all of those straight to 0,
    // producing a dead zone (no visible colour below ~brightness 20-24)
    // that was worse than the original hue-drift bug this table fixes.
    uint16_t out = ((uint16_t)g * brMax + 127) / 255;                  // re-project the gamma value back onto brMax, rounded
    return (out == 0) ? 1 : (uint8_t)out;                              // never let a nonzero input collapse to fully off
}

/**
 * Writes a gamma-corrected pixel: caps brightness to LED_BRIGHTNESS_MAX,
 * gamma-corrects the HSV "value" once (preserving hue/saturation exactly
 * instead of distorting them per-channel), tracks the colour-changed
 * state for delta sync, and writes to the correct physical strip.
 * Called by ~115 call sites - every effect that changes a pixel calls this
 * right after TG_BRIGHTNESS()/TG_COLOR() report a step.
 *
 * @param p     Global LED index.
 * @param r     Red channel, 0-255.
 * @param g     Green channel, 0-255.
 * @param b     Blue channel, 0-255.
 * @param brVal Brightness, 0-LED_BRIGHTNESS_MAX (clamped).
 * @param s     True to also flag a pending refresh (calls Show()).
 * @returns void — writes the gamma-corrected pixel and tracks state as a side effect.
 */
void setPixel(int p, int r, int g, int b, int brVal, bool s) {     // writes a gamma-corrected pixel, tracks change/state
    if (p < 0 || p >= LED_NUM_TOTAL) return;                          // not a real pixel

    // Hard cap: neither HB nor the main strip may exceed LED_BRIGHTNESS_MAX
    // (one shared ceiling for both), no matter what produced brVal upstream -
    // the backstop for any caller that writes brightness directly.
    uint8_t brMax = LED_BRIGHTNESS_MAX;                                 // shared brightness ceiling
    if (brVal > brMax) brVal = brMax;                                   // clamp the requested brightness

    // Gamma-correct the colour's HSV "value" (the dominant channel) ONCE,
    // then rescale all three channels proportionally so their ratio to each
    // other is preserved exactly - i.e. hue/saturation never change, only
    // perceived brightness does. Gamma-correcting each channel
    // independently (the previous approach) does NOT preserve ratios,
    // because gamma is nonlinear (gamma(k*x) != k*gamma(x)): it distorted
    // hue at every brightness, not just low ones (e.g. pink's true G/R
    // ratio 192/255=0.75 came out as 0.47 at full brightness), and at low
    // brightness the gamma table's coarse output resolution (0/1/2) made
    // most colours round to the SAME value on every channel independently
    // of their actual hue - any colour looked white/grey until brightness
    // was high enough for channels to fall into different gamma buckets by
    // chance. Ceiling-preserving by construction, same as before
    // (applyGammaScaled(brMax, brMax) == brMax).
    uint8_t vRaw = (uint8_t)r;                                          // the HSV "value" - the dominant raw channel
    if ((uint8_t)g > vRaw) vRaw = (uint8_t)g;                           // check green
    if ((uint8_t)b > vRaw) vRaw = (uint8_t)b;                           // check blue

    uint8_t scaledR, scaledG, scaledB;                                  // final gamma-corrected channels to actually write
    if (vRaw == 0) {                                                     // fully black - nothing to scale
        scaledR = scaledG = scaledB = 0;                                 // stay black
    } else {                                                             // real colour - gamma-correct once, then rescale
        uint8_t scaledV = (uint8_t)(((uint16_t)vRaw * brVal + 1) >> 8); // dominant channel scaled to the current brightness
        // (v*brVal+1)>>8 truncates to 0 for any vRaw<255 at brVal=1 (e.g.
        // grey 128,128,128 -> 129>>8 = 0) - applyGammaScaled()'s own
        // nonzero-floor can't rescue that, it only guards against ITS OWN
        // output rounding to 0, not a pre-gamma input that's already 0.
        // Without this, any commanded colour whose brightest channel isn't
        // exactly 255 goes fully black at the lowest brightness step.
        if (scaledV == 0 && brVal > 0) scaledV = 1;                     // never let a real brightness collapse the value to 0
        uint8_t gammaV = applyGammaScaled(scaledV, brMax);              // gamma-correct the scaled value once
        scaledR = (uint8_t)(((uint16_t)r * gammaV + vRaw / 2) / vRaw); // rescale red proportionally to preserve hue/saturation
        scaledG = (uint8_t)(((uint16_t)g * gammaV + vRaw / 2) / vRaw); // rescale green proportionally to preserve hue/saturation
        scaledB = (uint8_t)(((uint16_t)b * gammaV + vRaw / 2) / vRaw); // rescale blue proportionally to preserve hue/saturation
    }

    // Per-pixel trace, off by default (Verbose only) - fires once per
    // setPixel() call (~115 call sites, every LED every tick of every
    // animation), same intentionally-chatty tradeoff as TG_BRIGHTNESS()/
    // TG_COLOR() above. r(scaledR) shows the commanded colour next to the
    // actual post-gamma value written to the strip.
    DLOGV_LED("p=[%d] r=[%d(%d)] g=[%d(%d)] b=[%d(%d)] brVal=[%d]",
        p, r, scaledR, g, scaledG, b, scaledB, brVal);                 // verbose log of the commanded vs post-gamma values

    uint8_t stR = (brVal > 0) ? (uint8_t)r : 0;                        // stored (undistorted) red, forced to 0 when fully off
    uint8_t stG = (brVal > 0) ? (uint8_t)g : 0;                        // stored (undistorted) green, forced to 0 when fully off
    uint8_t stB = (brVal > 0) ? (uint8_t)b : 0;                        // stored (undistorted) blue, forced to 0 when fully off

    // Colour-changed check deliberately ignores brightness-only steps - a
    // fade at constant hue shouldn't spam the app's colour view every tick;
    // stR/stG/stB already collapse to black at brVal==0 so on/off
    // transitions still register as a colour change here.
    bool changed = (LED::State.CurrentColor[p].r != stR || LED::State.CurrentColor[p].g != stG || LED::State.CurrentColor[p].b != stB); // whether the stored (undistorted) colour actually changed

    LED::State.CurrentColor[p]      = CRGB(stR, stG, stB);             // commit the new stored colour
    LED::State.CurrentBrightness[p] = brVal;                            // commit the new stored brightness

    if (p == LED_START_I_HB) { scaledR = 0; scaledG = 0; scaledB = 0; } // HB's representative slot is a fake logical LED - never written to real hardware

    LED::H_writeStripPixel(p, scaledR, scaledG, scaledB);              // write the gamma-corrected colour to the physical strip

    if (changed) {                                                      // the stored colour actually changed
        int markIdx = (p >= LED_START_I_HB) ? LED_START_I_HB : p;      // HB collapses to its single representative slot
        MarkChanged(markIdx);                                           // flag it dirty for delta sync
    }

    if (s) Show();                                                      // caller asked for an immediate refresh flag too
}

/**
 * Sets every LED to a given colour/brightness.
 *
 * @param r  Red channel.
 * @param g  Green channel.
 * @param b  Blue channel.
 * @param br Brightness.
 * @returns void — sets every LED and flags a refresh as a side effect.
 */
void setAll(int r, int g, int b, int br) {                          // sets every LED to a given colour/brightness
    for (int i = 0; i < LED_NUM_TOTAL; i++) setPixel(i, r, g, b, br, false); // apply to every physical LED
    Show();                                                             // flag a pending refresh
}

/**
 * Sets or clears one LED's selection bit.
 *
 * @param l     LED index.
 * @param state New selection state.
 * @returns void — updates the selection bitmask as a side effect.
 */
void Select(int l, bool state) {                                    // sets/clears one LED's selection bit
    if (l < 0 || l >= LED_NUM) return;                                // not a logical LED
    if (state) BIT_SET(LED::State.Selected, l);                        // mark selected
    else       BIT_CLEAR(LED::State.Selected, l);                      // mark deselected
}

/**
 * Backstop: neither HB nor the main strip may exceed LED_BRIGHTNESS_MAX
 * (mirrors setPixel()'s own cap, one shared ceiling for both) - without
 * clamping here, a caller's lux-boosted target above the ceiling would step
 * CurrentBrightness toward an unreachable value forever (this froze the
 * TV-on HB Quad-Point/Center-Bloom effects partway through in production).
 *
 * `callerInc` is accepted but ignored, same reasoning as
 * stepColorProportional()'s - the step size is now dynamicInc()'d from
 * the actual distance to travel instead of a fixed EE-setting value.
 *
 * @param led          LED index.
 * @param brVal        Target brightness, clamped to LED_BRIGHTNESS_MAX.
 * @param callerInc    Accepted but ignored, kept for signature compatibility.
 * @param lisensReset  True to reset the light-sensor sample timer.
 * @returns true if the brightness actually moved.
 */
bool TG_BRIGHTNESS(int led, int brVal, uint8_t callerInc, bool lisensReset) { // steps one LED's brightness toward brVal
    (void)callerInc;                                                  // unused, the step size is computed below
    if (led < 0 || led >= LED_NUM_TOTAL) return false;                // not a real pixel
    if (brVal > LED_BRIGHTNESS_MAX) brVal = LED_BRIGHTNESS_MAX;       // int, so a 1.5x bloom above 255 is capped here instead of wrapping to a dim value
    if (brVal < 0) brVal = 0;                                         // never below off
    const uint8_t before = LED::State.CurrentBrightness[led];          // brightness before this step
    const uint8_t inc = dynamicInc(abs((int)brVal - (int)before));     // proportional step size for this distance
    bool changed = TG_Step(LED::State.CurrentBrightness[led], brVal, inc); // step the stored brightness

    // Per-tick trace, off by default (Verbose only) - this is the primitive
    // every brightness fade/animation steps through every frame, so turning
    // it on floods the console with one line per LED per tick by design,
    // same tradeoff the old firmware's base ENABLE_LOG_LED made.
    DLOGV_LED("led=[%d] target=[%d] inc=[%d] changed=[%d]", led, brVal, inc, (int)changed); // verbose log of this step

    if (changed) {                                                      // the brightness actually moved
        if (led >= LED_START_I_HB) {                                    // this is an HB pixel
            // HB's representative slot backs AppLink.cpp's flushColorSync()
            // wire-60/61 injection (the app's live HB swatch) - mark on
            // every real step, not just an on/off edge, so the swatch
            // reflects HB's actual settled colour once a fade/effect
            // finishes, same as TG_COLOR() already does unconditionally.
            // Safe bandwidth-wise: flushColorSync() only ever sends the
            // coalesced, rate-limited *pending* flush, not one message per
            // tick.
            MarkChanged(LED_START_I_HB);                                // flag HB's representative slot dirty
        } else {                                                         // this is a main-strip pixel
            // Main strip: no per-LED "live brightness" view in the app, so
            // only the visibility edge (fully off <-> lit) is worth a sync -
            // colour moves are already marked separately by TG_COLOR().
            const bool wasOff = (before == 0);                          // was fully off before this step
            const bool isOff  = (LED::State.CurrentBrightness[led] == 0); // is fully off after this step
            if (wasOff != isOff) MarkChanged(led);                      // only mark on a real on/off edge
        }
    }
    if (lisensReset) LISENS::ResetTime();                               // caller wants the light-sensor timer reset too
    return changed;                                                     // report whether it moved
}

/**
 * TG_BRIGHTNESS variant that renders using the LED's TargetColor.
 *
 * @param led         LED index.
 * @param brVal       Target brightness.
 * @param inc         Accepted but ignored, kept for signature compatibility.
 * @param lisensReset True to reset the light-sensor sample timer.
 * @returns true if the brightness actually moved.
 */
bool TG_BRIGHTNESS_ToTargetColor(int led, int brVal, uint8_t inc, bool lisensReset) { // steps brightness, renders with the target colour
    if (TG_BRIGHTNESS(led, brVal, inc, lisensReset)) {                 // step brightness
        setPixel(led, LED::State.TargetColor[led].r, LED::State.TargetColor[led].g, LED::State.TargetColor[led].b, LED::State.CurrentBrightness[led], false); // repaint with the target colour
        return true;                                                    // it moved
    }
    return false;                                                       // no change
}

/**
 * TG_BRIGHTNESS variant that renders using the LED's CurrentColor.
 *
 * @param led         LED index.
 * @param brVal       Target brightness.
 * @param inc         Accepted but ignored, kept for signature compatibility.
 * @param lisensReset True to reset the light-sensor sample timer.
 * @returns true if the brightness actually moved.
 */
bool TG_BRIGHTNESS_ToCurrentColor(int led, int brVal, uint8_t inc, bool lisensReset) { // steps brightness, renders with the current colour
    if (TG_BRIGHTNESS(led, brVal, inc, lisensReset)) {                 // step brightness
        setPixel(led, LED::State.CurrentColor[led].r, LED::State.CurrentColor[led].g, LED::State.CurrentColor[led].b, LED::State.CurrentBrightness[led], false); // repaint with the current colour
        return true;                                                    // it moved
    }
    return false;                                                       // no change
}

/**
 * TG_BRIGHTNESS variant that renders using the LED's StoredColor.
 *
 * @param led         LED index.
 * @param brVal       Target brightness.
 * @param inc         Accepted but ignored, kept for signature compatibility.
 * @param lisensReset True to reset the light-sensor sample timer.
 * @returns true if the brightness actually moved.
 */
bool TG_BRIGHTNESS_ToStoredColor(int led, int brVal, uint8_t inc, bool lisensReset) { // steps brightness, renders with the stored colour
    if (TG_BRIGHTNESS(led, brVal, inc, lisensReset)) {                 // step brightness
        setPixel(led, LED::State.StoredColor[led].r, LED::State.StoredColor[led].g, LED::State.StoredColor[led].b, LED::State.CurrentBrightness[led], false); // repaint with the stored colour
        return true;                                                    // it moved
    }
    return false;                                                       // no change
}

/**
 * Steps a LED's CurrentColor toward a target RGB, proportionally
 * (see stepColorProportional()), and marks it changed.
 *
 * @param led         LED index.
 * @param r           Target red channel.
 * @param g           Target green channel.
 * @param b           Target blue channel.
 * @param inc         Sanitized to at least 1, but the real step size is dynamicInc()'d internally.
 * @param lisensReset True to reset the light-sensor sample timer.
 * @returns true if the colour actually moved.
 */
bool TG_COLOR(int led, int r, int g, int b, int inc, bool lisensReset) { // steps a LED's CurrentColor toward target RGB
    if (led < 0 || led >= LED_NUM_TOTAL) return false;                // not a real pixel
    bool changed = stepColorProportional(LED::State.CurrentColor[led], r, g, b, inc); // step the live colour

    // Per-tick trace, off by default (Verbose only) - see TG_BRIGHTNESS()'s
    // comment on why this is intentionally chatty when turned on.
    DLOGV_LED("led=[%d] target=[%d,%d,%d] inc=[%d] changed=[%d]", led, r, g, b, inc, (int)changed); // verbose log of this step

    if (changed) {                                                      // the colour actually moved
        int markIdx = (led >= LED_START_I_HB) ? LED_START_I_HB : led;  // HB collapses to its single representative slot
        MarkChanged(markIdx);                                           // flag it dirty for delta sync
    }
    if (lisensReset) LISENS::ResetTime();                               // caller wants the light-sensor timer reset too
    return changed;                                                     // report whether it moved
}

/**
 * Steps a LED's TargetColor toward a target RGB, proportionally - used to
 * stage an in-progress animation target rather than the rendered colour itself.
 *
 * @param led         LED index.
 * @param r           Target red channel.
 * @param g           Target green channel.
 * @param b           Target blue channel.
 * @param inc         Sanitized to at least 1, but the real step size is dynamicInc()'d internally.
 * @param lisensReset True to reset the light-sensor sample timer.
 * @returns true if the target colour actually moved.
 */
bool TG_TEMPCOLOR(int led, int r, int g, int b, int inc, bool lisensReset) { // steps a LED's TargetColor toward target RGB
    if (led < 0 || led >= LED_NUM_TOTAL) return false;                // not a real pixel
    bool changed = stepColorProportional(LED::State.TargetColor[led], r, g, b, inc); // step the scratch colour
    if (lisensReset) LISENS::ResetTime();                               // caller wants the light-sensor timer reset too
    return changed;                                                     // report whether it moved
}

/**
 * Fades every LED's brightness to zero, repainting each that moved.
 *
 * @param brInc Accepted but ignored, kept for signature compatibility.
 * @returns true if any LED was still fading.
 */
bool FadeAllToZero(uint8_t brInc) {                                 // fades every LED's brightness to zero
    bool anyChanged = false;                                            // true if any LED is still fading
    for (int i = 0; i < LED_NUM_TOTAL; i++) {                           // walk every physical LED
        if (TG_BRIGHTNESS(i, 0, brInc, false)) {                       // step this LED's brightness toward zero
            setPixel(i, LED::State.CurrentColor[i].r, LED::State.CurrentColor[i].g, LED::State.CurrentColor[i].b, LED::State.CurrentBrightness[i], false); // repaint at the stepped brightness
            anyChanged = true;                                           // still fading
        }
    }
    return anyChanged;                                                   // report whether anything is still fading
}

/* -- change tracking ------------------------------------------------------ */

/**
 * Flags one LED as changed, pending delta sync.
 *
 * @param ledIdx LED index to flag.
 * @returns void — sets the dirty bit as a side effect.
 */
void MarkChanged(int ledIdx) {                                      // flags one LED as changed for delta sync
    if (ledIdx >= 0 && ledIdx < LED_NUM) BIT_SET(LED::State.Changed, ledIdx); // set the dirty bit if in range
}

/**
 * Flags a range of LEDs [start, end] as changed, pending delta sync.
 *
 * @param start First LED index, clamped to 0.
 * @param end   Last LED index, clamped to LED_NUM-1.
 * @returns void — sets the dirty bits as a side effect.
 */
void MarkChangedRange(int start, int end) {                        // flags a range of LEDs as changed for delta sync
    if (start < 0) start = 0;                                          // clamp the lower bound
    if (end >= LED_NUM) end = LED_NUM - 1;                             // clamp the upper bound
    for (int i = start; i <= end; i++) BIT_SET(LED::State.Changed, i); // set every dirty bit in the range
}

/**
 * Counts how many LEDs are currently marked changed.
 *
 * @returns Count of LEDs currently marked changed.
 */
uint8_t getChangedCount() {                                         // counts LEDs currently marked changed
    int count = 0;                                                     // running count
    int bytes = (LED_NUM + 7) >> 3;                                    // number of bytes in the dirty bitmask
    for (int i = 0; i < bytes; i++) count += __builtin_popcount(LED::State.Changed[i]); // sum the set bits in each byte
    return count;                                                       // total dirty count
}

/**
 * Checks whether a given LED index is marked changed.
 *
 * @param ledIdx LED index to check.
 * @returns true if LED index is marked changed.
 */
bool IsChanged(int ledIdx) {                                        // checks if a LED index is marked changed
    if (ledIdx >= 0 && ledIdx < LED_NUM) return BIT_TEST(LED::State.Changed, ledIdx); // test the dirty bit if in range
    return false;                                                       // out of range - never changed
}

/* -- lux compensation ------------------------------------------------------ */

/**
 * Maps a raw brightness value through the current lux level's offset table.
 *
 * @param b Raw brightness (0-APP_BRIGHT).
 * @returns The lux-compensated brightness.
 */
uint8_t getLuxBrightness(int b) {                                   // maps raw brightness through the lux offset table
    int baseBr    = map(b, 0, APP_BRIGHT, 3, LED_BRIGHTNESS_MAX);      // rescale the raw value onto the visible range
    int luxIndex  = constrain(LISENS::State.Lux, 1, 4) - 1;            // current lux level, 0-based index
    int luxOffset = LUX_BRIGHTNESS_OFFSET[luxIndex];                   // this lux level's brightness offset
    return (uint8_t)constrain(baseBr + luxOffset, 0, 255);             // apply the offset, clamped to a valid byte
}

/**
 * Returns the current lux level as a speed-scaling factor.
 *
 * @returns Current lux level as a speed-scaling factor, minimum 1.
 */
uint16_t getLuxAdaptFactor() {                                      // returns the current lux level as a speed-scaling factor
    int f = LISENS::State.Lux;                                         // current lux level
    return (f < 1) ? 1 : (uint16_t)f;                                  // floor at 1 to avoid a zero divisor elsewhere
}

/**
 * Scales a delay by the current lux adaptation factor (brighter rooms
 * animate faster).
 *
 * @param del Base delay, ms.
 * @returns The lux-scaled delay, minimum 1.
 */
uint16_t getLuxAdaptDelay(uint16_t del) {                           // scales a delay by the current lux level
    uint16_t d = del / getLuxAdaptFactor();                            // divide the delay by the lux factor
    return (d < 1) ? 1 : d;                                            // floor at 1ms
}

/**
 * Scales an increment by the current lux adaptation factor.
 *
 * @param inc Base increment.
 * @returns The lux-scaled increment, capped at 255.
 */
uint16_t getLuxAdaptInc(uint16_t inc) {                             // scales an increment by the current lux level
    uint32_t v = (uint32_t)inc * getLuxAdaptFactor();                  // multiply the increment by the lux factor
    return (v > 255) ? 255 : (uint16_t)v;                              // clamp to a valid byte
}

/* -- HB helpers ------------------------------------------------------------ */

/**
 * Returns HB's lux-compensated base brightness, capped at the shared ceiling.
 * Called by _debug_all, T_LUX_BR_CHANGE, and 13/14 idle HB effects.
 *
 * @returns The lux-compensated HB base brightness, capped.
 */
int HB_GetBaseBr() {                                                 // returns lux-compensated HB base brightness, capped
    int br = getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // lux-compensated brightness from the stored value
    return (br > LED_BRIGHTNESS_MAX) ? LED_BRIGHTNESS_MAX : br;       // cap at the shared ceiling
}

/**
 * Sets every HB pixel to a given colour/brightness.
 *
 * @param r    Red channel.
 * @param g    Green channel.
 * @param b    Blue channel.
 * @param br   Brightness.
 * @param show True to also flag a pending refresh.
 * @returns void — sets every HB pixel as a side effect.
 */
void HB_SetAll(uint8_t r, uint8_t g, uint8_t b, uint8_t br, bool show) { // sets every HB pixel to a given colour/brightness
    for (int i = 0; i < LED_HB_NUM; i++) setPixel(HB(i), r, g, b, br, false); // apply to every HB pixel
    if (show) Show();                                                   // caller wants an immediate refresh flag too
}

/**
 * Sets every HB pixel from its own TargetColor at a given brightness.
 *
 * @param br   Brightness.
 * @param show True to also flag a pending refresh.
 * @returns void — sets every HB pixel from TargetColor as a side effect.
 */
void HB_SetFromPreColor(uint8_t br, bool show) {                    // sets every HB pixel from its TargetColor at a given brightness
    for (int i = 0; i < LED_HB_NUM; i++) {                             // walk every HB pixel
        int p = HB(i);                                                  // this pixel's real index
        setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, br, false); // paint with its own target colour
    }
    if (show) Show();                                                   // caller wants an immediate refresh flag too
}

/**
 * Sets one HB pixel from its own TargetColor at a given brightness.
 *
 * @param i  HB zone-relative index.
 * @param br Brightness.
 * @returns void — sets the one HB pixel as a side effect.
 */
void HB_SetPixelFromPreColor(int i, uint8_t br) {                  // sets one HB pixel from its TargetColor
    int p = HB(i);                                                     // this pixel's real index
    setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, br, false); // paint with its own target colour
}

/* -- misc -------------------------------------------------------------------- */

/**
 * Converts a hue byte to an RGB triplet via a fast 3-phase HSV wheel.
 *
 * @param h Hue, 0-255.
 * @param r Out-param, red channel.
 * @param g Out-param, green channel.
 * @param b Out-param, blue channel.
 * @returns void — fills r/g/b as a side effect.
 */
void HsvToRgb(uint8_t h, uint8_t &r, uint8_t &g, uint8_t &b) {     // converts a hue byte to an RGB triplet
    if (h < 85)       { r = 255 - h * 3; g = h * 3;        b = 0; }    // first third of the wheel
    else if (h < 170) { h -= 85;  r = 0; g = 255 - h * 3;  b = h * 3; } // second third of the wheel
    else              { h -= 170; r = h * 3; g = 0;        b = 255 - h * 3; } // final third of the wheel
}

/**
 * Generates two hue-offset harmonious random colours.
 *
 * @param outA Out-param, first colour.
 * @param outB Out-param, second colour.
 * @returns void — fills outA/outB as a side effect.
 */
void getHarmoniousPair(CHSV &outA, CHSV &outB) {                   // generates two hue-offset harmonious random colours
    static const uint8_t offsets[] = { 128, 96, 160, 85, 170, 64 };    // pleasing hue-offset choices
    uint8_t hA  = random(256);                                         // random base hue
    uint8_t off = offsets[random(sizeof(offsets))];                    // random pleasing offset
    uint8_t hB  = hA + off;                                             // second hue, offset from the first
    outA = CHSV(hA, random(180, 255), random(180, 240));               // first colour, high saturation/value
    outB = CHSV(hB, random(180, 255), random(180, 240));               // second colour, high saturation/value
}

/**
 * Generates a distance-filtered random packed RGB colour - re-rolls until
 * the candidate hue is far enough from a pseudo-random reference to avoid
 * clustering near a recently-seen hue.
 *
 * @returns A packed 0xRRGGBB colour.
 */
uint32_t getRandomColor() {                                         // generates a distance-filtered random packed RGB colour
    uint16_t randSeed16 = random(65536);                                // random 16-bit seed
    uint8_t  rand8      = (uint8_t)((randSeed16 * 2053 + 13849 + (randSeed16 >> 8)) & 0xFF); // derived reference hue
    uint8_t randIndex = 0, x = 0, y = 0, d = 0;                        // candidate hue and its distance from the reference
    while (d < 42) {                                                    // re-roll until far enough from the reference
        randIndex = random(256);                                        // roll a candidate hue
        x = abs(rand8 - randIndex);                                     // direct distance
        y = 255 - x;                                                     // wrapped distance
        d = (x < y) ? x : y;                                             // the shorter of the two (true hue-wheel distance)
    }
    randIndex = 255 - randIndex;                                        // invert the accepted hue
    if (randIndex < 85) {                                                // first third of the wheel
        return ((uint32_t)(255 - randIndex * 3) << 16) | (uint32_t)(randIndex * 3); // pack red-to-green transition
    } else if (randIndex < 170) {                                        // second third of the wheel
        randIndex -= 85;                                                 // rebase into this third's local range
        return ((uint32_t)(randIndex * 3) << 8) | (255 - randIndex * 3); // pack green-to-blue transition
    } else {                                                              // final third of the wheel
        randIndex -= 170;                                                // rebase into this third's local range
        return ((uint32_t)(randIndex * 3) << 16) | ((uint32_t)(255 - randIndex * 3) << 8); // pack blue-to-red transition
    }
}

/**
 * Sets the EE_TV_RANDOM_COLOR_START flag.
 *
 * @param z New flag value.
 * @returns void — updates the setting as a side effect.
 */
void setRandomColor(bool z) {                                       // sets the EE_TV_RANDOM_COLOR_START flag
    EE::Set(EE_TV_RANDOM_COLOR_START, z);                              // commit the new flag value
}

/**
 * Sets TargetColor for every currently-selected LED.
 *
 * @param r Red channel.
 * @param g Green channel.
 * @param b Blue channel.
 * @returns void — stages the target colour for every selected LED as a side effect.
 */
void setColorToSelected(uint8_t r, uint8_t g, uint8_t b) {         // sets TargetColor for every selected LED
    if (APP::State.SelectedCacheDirty) APP::RefreshSelectedCache();    // rebuild the selection cache if stale
    for (int i = 0; i < APP::State.SelectedCount; i++) {                // walk every selected LED
        int idx = APP::State.SelectedLedCache[i];                       // this LED's real index
        LED::State.TargetColor[idx].r = r;                              // stage the red channel
        LED::State.TargetColor[idx].g = g;                              // stage the green channel
        LED::State.TargetColor[idx].b = b;                              // stage the blue channel
    }
}

/**
 * Sets StoredBrightness for every currently-selected LED.
 *
 * @param br Brightness.
 * @returns void — stages the target brightness for every selected LED as a side effect.
 */
void setBrightnessToSelected(uint8_t br) {                          // sets StoredBrightness for every selected LED
    if (APP::State.SelectedCacheDirty) APP::RefreshSelectedCache();    // rebuild the selection cache if stale
    for (int i = 0; i < APP::State.SelectedCount; i++) {                // walk every selected LED
        LED::State.StoredBrightness[APP::State.SelectedLedCache[i]] = br; // stage its new stored brightness
    }
}

/**
 * Returns the configured LED refresh interval, ms.
 *
 * @returns Configured LED refresh interval in ms.
 */
uint16_t getFpsLimitMs() {                                           // returns the configured LED refresh interval in ms
    uint8_t idx = EE::Get(EE_OTHER_LED_FPS);                           // configured FPS preset index
    if (idx >= LED_FPS_OPTIONS_TOTAL) idx = LED_FPS_DEFAULT_INDEX;    // fall back to the default if out of range
    return pgm_read_byte(&LED_FPS_TABLE[idx]);                        // look up the matching per-tick delay
}

/**
 * Checks whether a refresh is due per the FPS cap.
 *
 * @param now Current TimeNow snapshot.
 * @returns true if a refresh is due per FPS cap.
 */
bool ShouldRefresh(uint32_t now) {                                  // checks if a refresh is due per the FPS cap
    return LED::State.NeedsUpdate && (LED::State.LastUpdateTime == 0 || (uint32_t)(now - LED::State.LastUpdateTime) >= getFpsLimitMs()); // pending AND enough time has elapsed
}

/**
 * Fisher-Yates shuffles a byte array in place.
 *
 * @param array Array to shuffle.
 * @param size  Number of elements in array.
 * @returns void — shuffles the array in place as a side effect.
 */
void shuffleArray(uint8_t *array, int size) {                      // Fisher-Yates shuffles a byte array
    for (int n = size - 1; n > 0; n--) {                               // walk from the end down to index 1
        uint8_t r = random(n + 1);                                      // pick a random index in [0, n]
        uint8_t t = array[n];                                           // swap array[n] and array[r]
        array[n]  = array[r];                                         // move the randomly picked entry up
        array[r]  = t;                                                // finish the swap
    }
}

/* -- zone colour helpers ---------------------------------------------------- */

/**
 * Sets the motion-lit zones (COM/BED/HB) to a given colour, persisting it
 * to EEPROM.
 *
 * @param r  Red channel.
 * @param g  Green channel.
 * @param b  Blue channel.
 * @param br Raw brightness (lux-compensated internally).
 * @returns void — sets the motion zone colour, persists to EEPROM as a side effect.
 */
void MOTION_SetColor(int r, int g, int b, int br) {                 // sets motion zone colour, persists to EEPROM
    DLOGV_LED("MOTION_SetColor rgb=[%d,%d,%d] br=[%d]", r, g, b, br); // verbose log of the request
    const int  brVal   = getLuxBrightness(br);                        // lux-compensated brightness
    const bool skipCOM = (MOTION::State.Status == motBED);            // BED-only trigger doesn't light COM

    if (!skipCOM) for (int i = 0; i < LED_COM_NUM; i++) setPixel(COM(i), r, g, b, brVal, false); // light the COM zone unless skipped
    for (int i = 0; i < LED_BED_NUM; i++) setPixel(BED(i), r, g, b, brVal, false); // light the BED zone
    HB_SetAll(r, g, b, brVal, false);                                  // light HB too
    Show();                                                             // flag a pending refresh

    MOTION::State.Color.r = r;                                         // persist the chosen colour - red channel
    MOTION::State.Color.g = g;                                         // persist the chosen colour - green channel
    MOTION::State.Color.b = b;                                         // persist the chosen colour - blue channel
    EE::MarkMotionChanged();                                           // flag the motion colour block dirty
    EE::WriteTime();                                                   // schedule the EEPROM write
}

/**
 * Sets the non-TV zones (COM/BED/LAMP/HB) to the ambilight stream's
 * averaged colour, persisting it to EEPROM.
 *
 * @param r  Red channel.
 * @param g  Green channel.
 * @param b  Blue channel.
 * @param br Raw brightness (lux-compensated internally).
 * @returns void — sets the non-TV zones to the stream colour, persists as a side effect.
 */
void UDPRAW_SetColor(int r, int g, int b, int br) {                 // sets non-TV zones to stream colour, persists
    const int brVal = getLuxBrightness(br);                           // lux-compensated brightness
    for (int i = 0; i < LED_COM_NUM;  i++) setPixel(COM(i),  r, g, b, brVal, false); // light the COM zone
    for (int i = 0; i < LED_BED_NUM;  i++) setPixel(BED(i),  r, g, b, brVal, false); // light the BED zone
    for (int i = 0; i < LED_LAMP_NUM; i++) setPixel(LAMP(i), r, g, b, brVal, false); // light the LAMP zone
    HB_SetAll(r, g, b, brVal, false);                                  // light HB too

    // Show() alone wouldn't reach hardware here - Refresh() bails while
    // UDPRAW is active and this only fires on a discrete change, not per
    // packet, so an immediate push is cheap and correct.
    stripBack.show();                                                  // push the back strip immediately
    stripHB.show();                                                    // push the HB strip immediately

    LED::State.StreamColor.r    = r;                                   // persist the chosen colour - red channel
    LED::State.StreamColor.g    = g;                                   // persist the chosen colour - green channel
    LED::State.StreamColor.b    = b;                                   // persist the chosen colour - blue channel
    LED::State.StreamBrightness = br;                                  // persist the chosen raw brightness
    EE::MarkUdpChanged();                                              // flag the ambilight colour block dirty
    EE::WriteTime();                                                   // schedule the EEPROM write
}

/**
 * Splits every zone left/right into two stored colours (dual-colour
 * mode), one call per zone including HB's own brightness setting.
 *
 * @param r1 Left red channel.
 * @param g1 Left green channel.
 * @param b1 Left blue channel.
 * @param r2 Right red channel.
 * @param g2 Right green channel.
 * @param b2 Right blue channel.
 * @returns void — splits every zone's stored colour as a side effect.
 */
void setDualColorMapping(uint8_t r1, uint8_t g1, uint8_t b1, uint8_t r2, uint8_t g2, uint8_t b2) { // splits every zone left/right into two stored colours
    struct ZoneInfo { int start; int count; int brIdx; };              // one zone's bounds + brightness setting id
    static const ZoneInfo zones[] = {                                   // every zone this mapping applies to
        { LED_START_I_TV,   LED_TV_NUM,   EE_TV_BR_TV   },            // TV ring
        { LED_START_I_COM,  LED_COM_NUM,  EE_TV_BR_COM  },            // COM zone
        { LED_START_I_UCOM, LED_UCOM_NUM, EE_TV_BR_UCOM },            // UCOM zone
        { LED_START_I_BED,  LED_BED_NUM,  EE_TV_BR_BED  },            // BED zone
        { LED_START_I_LAMP, LED_LAMP_NUM, EE_TV_BR_LAMP },            // LAMP zone
        // HB's own dual-color brightness (id 45, "HEARTBEAT" on the app's
        // Dual Color tab). Only the fake placeholder slot (count=1) gets
        // written here - T_DUAL_COLOR/T_SHAKE_DUAL_COLOR read it back via
        // StoredBrightness[LED_START_I_HB] for every real HB pixel; the
        // StoredColor write below is harmless/unused for HB (its actual
        // rendered colour is set separately, split red/blue by both
        // callers), same as every other zone's write here.
        { LED_START_I_HB,   LED_HB_NUM_FAKE, EE_HB_BRIGHTNESS },      // HeartBeat, one shared slot
    };
    static const int NUM_ZONES = sizeof(zones) / sizeof(zones[0]);     // total zone count

    for (int z = 0; z < NUM_ZONES; z++) {                               // walk every zone
        const ZoneInfo &zone = zones[z];                                 // this zone's bounds
        const int       half = zone.count >> 1;                         // this zone's left/right split point
        const uint8_t   br   = EE::Get(zone.brIdx);                     // this zone's configured brightness
        for (int i = 0; i < zone.count; i++) {                           // walk every pixel in this zone
            int n = (zone.start == LED_START_I_UCOM) ? UCOM(i) : (zone.start + i); // resolve via UCOM's reversed mapper, or direct offset
            const bool left = (i < half);                                // whether this pixel is in the left half
            LED::State.StoredColor[n]      = left ? CRGB(r1, g1, b1) : CRGB(r2, g2, b2); // store the matching half's colour
            LED::State.StoredBrightness[n] = br;                         // store the zone's configured brightness
            EE::MarkColorChanged(n);                                     // flag this LED's colour dirty for EEPROM
        }
    }
}

/* -- transition tasks -------------------------------------------------------- */

/**
 * Steps every LED's brightness toward a fresh lux-compensated target,
 * preserving each pixel's current colour across the step. Once nothing
 * moves, hands off to HB's idle effect loop.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — steps every LED's brightness toward the lux target as a side effect.
 */
void T_LUX_BR_CHANGE(SCHED::TaskId taskId) {                        // steps every LED brightness toward fresh lux target
    (void)taskId;                                                       // unused parameter, silence the warning
    bool anyChanged = false;                                            // true if any LED is still stepping
    const int limit   = LED_NUM_TOTAL;                                  // total physical LED count
    const int brInc   = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */;   // raw EE - lux change is NOT speed-adapted
    const int hbTgtBr = HB_GetBaseBr();                                 // HB's lux-compensated target brightness

    for (int i = 0; i < limit; i++) {                                   // walk every physical LED
        const int targetBr = IsHB(i) ? hbTgtBr : getLuxBrightness(LED::State.StoredBrightness[i]); // HB uses its own base target, others their stored brightness
        if (TG_BRIGHTNESS(i, targetBr, brInc, false)) {                 // step brightness toward the target
            // setPixel() forces CurrentColor to black at brVal==0 - this call
            // only intends to re-render the SAME colour at a new brightness,
            // so snapshot+restore it around the call (see 00_PLAN.md's
            // "setPixel black-at-zero" problem note).
            const CRGB steppedColor = LED::State.CurrentColor[i];       // snapshot the colour before repainting
            setPixel(i, steppedColor.r, steppedColor.g, steppedColor.b, LED::State.CurrentBrightness[i], false); // repaint at the new brightness
            LED::State.CurrentColor[i] = steppedColor;                  // restore the snapshotted colour (undoes setPixel()'s black-at-zero side effect)
            anyChanged = true;                                          // still stepping
        }
    }

    if (anyChanged) {                                                   // still stepping
        Show();                                                          // flag a pending refresh
    } else {                                                             // every LED has reached its target
        SCHED::KillAllUnlocked();                                       // clear any stray unlocked tasks
        HB::EndTask();                                                   // stop the currently-running HB effect
        HB::StartEffect(true, false, false);                            // resume HB's normal idle-effect loop
    }
}

/**
 * Arms the last phase of ambient mode: hold the picture for the configured
 * time, then fade everything out. The phase must be written into the NEW
 * task's scratch - AddTask() always starts a task with a cleared one.
 *
 * @param by     Name of the caller, for the log.
 * @param tickMs Fade tick once the hold time is over, ms.
 * @returns void.
 */
static void armAmbientHold(const char *by, uint32_t tickMs) {         // hold ambient mode, then fade out
    const uint32_t holdMin = EE::Get(EE_OTHER_AMBIENT_MODE_TIME);     // configured hold time, minutes
    if (holdMin == 0) return;                                         // 0 = stay on until switched off by hand
    const SCHED::TaskId id = SCHED::AddTask(by, "T_AMBIENT_MODE_ON", T_AMBIENT_MODE_ON, SCHED::Unit::MS, tickMs, holdMin * 60000UL, false); // first run is when the hold is over
    SCHED::ScratchFor(id).phase = 3;                                  // 3 = fade out and leave ambient mode
}

/**
 * Fades the selected LEDs' colour or brightness toward their target
 * (mode determined by S.paramA), then persists the result appropriately
 * (ambient background, stored colour, or dirty-flag for a stored
 * brightness change) and arms whatever follow-up task applies.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — fades selected LEDs and persists the result as a side effect.
 */
void T_SMOOTH_CHANGE(SCHED::TaskId taskId) {                        // fades selected LEDs' colour or brightness toward target
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                     // this task's private scratch state
    bool moving = false;                                                // true if any selected LED is still fading
    const int  inc              = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused
    const int  animationMode    = S.paramA;                             // 0 = colour mode, 1 = brightness mode
    const bool isBrightnessMode = (animationMode == 1);                // whether this run is a brightness fade

    if (S.phase == 0) S.phase = 1;                                      // initialize the phase on first tick

    if (APP::State.SelectedCacheDirty) APP::RefreshSelectedCache();    // rebuild the selection cache if stale

    for (int cacheIdx = 0; cacheIdx < APP::State.SelectedCount; cacheIdx++) { // walk every selected LED
        const int ledN = APP::State.SelectedLedCache[cacheIdx];         // this LED's real index
        const bool isHB       = IsHB(ledN);                             // whether this is the HB slot
        const int  iterations = isHB ? LED_HB_NUM : 1;                  // HB fans out to every real HB pixel, others just themselves
        const int  targetBr   = isBrightnessMode ? getLuxBrightness(LED::State.StoredBrightness[ledN]) : 0; // target brightness (unused in colour mode)
        const bool  hbDual = isHB && isBrightnessMode && EE::Get(EE_HB_DUAL_COLOR); // whether HB should render as a dual-colour split
        const int   halfPt = LED_HB_LEFT_NUM;                           // HB's real physical center, for the dual-colour split

        for (int i = 0; i < iterations; i++) {                          // walk every real pixel this LED fans out to
            const int idx       = isHB ? HB(i) : ledN;                  // resolve the real pixel index
            bool      ledChanged = false;                                // whether this pixel moved this tick

            if (isBrightnessMode) {                                      // brightness fade
                ledChanged = TG_BRIGHTNESS(idx, targetBr, inc, false);  // step brightness toward the target
            } else {                                                      // colour fade
                ledChanged = TG_COLOR(idx, LED::State.TargetColor[ledN].r, LED::State.TargetColor[ledN].g, LED::State.TargetColor[ledN].b, inc); // step colour toward the target
            }

            if (ledChanged) {                                            // this pixel moved
                CRGB renderColor;                                         // the colour to repaint with
                if (hbDual) {                                             // HB dual-colour split applies
                    const int ref = (i < halfPt) ? UCOM(0) : UCOM(1);    // left half uses UCOM(0), right half UCOM(1)
                    renderColor = LED::State.StoredColor[ref];           // pull the colour from that context LED
                } else {                                                  // solid colour
                    renderColor = isBrightnessMode ? LED::State.StoredColor[ledN] : LED::State.CurrentColor[idx]; // brightness mode keeps the stored colour, colour mode uses the stepped one
                }
                const CRGB steppedColor = LED::State.CurrentColor[idx]; // snapshot the stepped colour
                setPixel(idx, renderColor.r, renderColor.g, renderColor.b, LED::State.CurrentBrightness[idx], false); // repaint with the resolved colour
                if (!isBrightnessMode) LED::State.CurrentColor[idx] = steppedColor; // restore the stepped colour (undoes setPixel() overwriting it with renderColor)
                moving = true;                                            // still fading
            }
        }
    }

    if (moving) {                                                       // still fading
        Show();                                                          // flag a pending refresh
        return;                                                          // wait for the next tick
    }

    // A colour fade and a brightness fade can run side by side. The first one
    // to finish must only end itself, or it would freeze the other half way.
    SCHED::KillId(taskId);                                            // this fade is done
    const bool otherFade = SCHED::IsTaskNameActive("T_SMOOTH_CHANGE"); // is its sibling still moving?
    if (!otherFade) SCHED::KillAllUnlocked();                         // last one out clears the stage
    DLOG_LED("T_SMOOTH_CHANGE done, mode=[%s] selected=[%d] ambient=[%d]", isBrightnessMode ? "brightness" : "color", APP::State.SelectedCount, (int)APP::Am.Status); // trace the finished fade

    if (APP::Am.Status) {                                                // ambient mode is active
        // Copy only the LEDs actually in THIS fade - a blanket copy would
        // silently confirm a transiently-wrong CurrentColor (e.g. from
        // T_LUX_BR_CHANGE's brightness-0 self-refresh) into permanent storage.
        for (int cacheIdx = 0; cacheIdx < APP::State.SelectedCount; cacheIdx++) { // walk every selected LED
            const int ledN = APP::State.SelectedLedCache[cacheIdx];     // this LED's real index
            LED::State.AmbientBackgroundColor[ledN]      = LED::State.CurrentColor[ledN]; // persist as the new ambient background colour
            LED::State.AmbientBackgroundBrightness[ledN] = LED::State.CurrentBrightness[ledN]; // persist as the new ambient background brightness
            BIT_SET(EE_AmbientChanged, ledN);                            // flag it dirty for EEPROM
        }
    } else if (!isBrightnessMode) {                                     // a colour fade, not ambient mode
        for (int cacheIdx = 0; cacheIdx < APP::State.SelectedCount; cacheIdx++) { // walk every selected LED
            const int ledN = APP::State.SelectedLedCache[cacheIdx];     // this LED's real index
            LED::State.StoredColor[ledN] = LED::State.CurrentColor[ledN]; // persist the settled colour as the new stored colour
            BIT_SET(EE_ColorChanged, ledN);                              // flag it dirty for EEPROM
        }
        if (LED_NUM > LED_START_I_HB) {                                  // the strip actually has an HB slot
            CRGB hbColor = LED::State.CurrentColor[LED_NUM - 1];        // the settled HB colour
            for (int j = 0; j < LED_HB_NUM; j++) LED::State.TargetColor[HB(j)] = hbColor; // propagate it to every real HB pixel's target
        }
    } else {                                                             // a brightness fade
        for (int cacheIdx = 0; cacheIdx < APP::State.SelectedCount; cacheIdx++) { // walk every selected LED
            EE::MarkColorChanged(APP::State.SelectedLedCache[cacheIdx]); // flag it dirty for EEPROM (brightness lives in the same record)
        }
    }

    if (otherFade) { EE::WriteTime(); return; }                       // result stored, the sibling does the shared follow-up

    if (APP::Am.Status) {                                             // still in ambient mode
        armAmbientHold("T_SMOOTH_CHANGE", SMOOTH_CHANGE_TICK_MS * 3); // restart the hold timer
    } else if (!TV::State.Status) {                                   // TV is off: the lights go out by themselves
        SCHED::AddTask("T_SMOOTH_CHANGE", "T_LEDS_TO_OFF", T_LEDS_TO_OFF, SCHED::Unit::MS,
                     SMOOTH_CHANGE_TICK_MS * 3,
                     S_TO_MS(EE::Get(EE_OTHER_TO_OFF_TIME)), false); // arm the auto-off task
    }

    EE::WriteTime();                                                     // schedule the EEPROM write
    APP::updDeltaColors();                                               // push the settled colours to the app
    HB::StartEffect(true, false, false);                                // resume HB's normal idle-effect loop
}

/**
 * Fades all LEDs to black, then applies a dual-colour split (left/right)
 * and fades back up to the configured brightness.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — fades to black then applies the dual-colour split as a side effect.
 */
void T_DUAL_COLOR(SCHED::TaskId taskId) {                           // fades to black then applies dual-colour split
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                     // this task's private scratch state

    if (S.phase == 1) {                                                // fade-to-black phase
        if (FadeAllToZero(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */)) { // step every LED toward black
            Show();                                                      // still fading - flag a pending refresh
            return;                                                      // wait for the next tick
        }
        uint8_t r1 = LED::State.TargetColor[0].r, g1 = LED::State.TargetColor[0].g, b1 = LED::State.TargetColor[0].b; // left target colour
        uint8_t r2 = LED::State.TargetColor[1].r, g2 = LED::State.TargetColor[1].g, b2 = LED::State.TargetColor[1].b; // right target colour
        setDualColorMapping(r1, g1, b1, r2, g2, b2);                    // split every zone's stored colour left/right

        const int halfHb = LED_HB_LEFT_NUM;                              // HB's real physical center, for the dual-colour split
        for (int i = 0; i < LED_HB_NUM; i++) {                           // walk every HB pixel
            LED::State.CurrentColor[HB(i)].r = LED::State.TargetColor[(i < halfHb) ? 0 : 1].r; // seed HB's current colour - red channel
            LED::State.CurrentColor[HB(i)].g = LED::State.TargetColor[(i < halfHb) ? 0 : 1].g; // seed HB's current colour - green channel
            LED::State.CurrentColor[HB(i)].b = LED::State.TargetColor[(i < halfHb) ? 0 : 1].b; // seed HB's current colour - blue channel
        }

        APP::updDeltaColors();                                           // push the freshly-split colours to the app
        S.phase = 2;                                                     // move on to the fade-up phase
        SCHED::SetInterval(taskId, SCHED::Unit::MS, SMOOTH_CHANGE_TICK_MS); // schedule the fade-up tick cadence
        return;                                                          // done for this tick
    }

    if (S.phase == 2) {                                                // fade-up-to-target-brightness phase
        bool      moving    = false;                                    // true if any LED is still fading up
        const int fadeInc   = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused
        const int hbTgtBr   = getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // HB's lux-compensated target brightness

        for (int i = 0; i < LED_NUM_TOTAL; i++) {                        // walk every physical LED
            const bool isHB    = IsHB(i);                                 // whether this is an HB pixel
            const int  targetBr = isHB ? hbTgtBr : getLuxBrightness(LED::State.StoredBrightness[i]); // HB uses its own target, others their stored brightness
            if (TG_BRIGHTNESS(i, targetBr, fadeInc, false)) {            // step brightness toward the target
                uint8_t r = isHB ? LED::State.CurrentColor[i].r : LED::State.StoredColor[i].r; // HB uses its already-split colour, others their stored colour
                uint8_t g = isHB ? LED::State.CurrentColor[i].g : LED::State.StoredColor[i].g; // green channel from the same source
                uint8_t b = isHB ? LED::State.CurrentColor[i].b : LED::State.StoredColor[i].b; // blue channel from the same source
                setPixel(i, r, g, b, LED::State.CurrentBrightness[i], false); // repaint at the stepped brightness
                moving = true;                                            // still fading
            }
        }

        if (moving) { Show(); return; }                                  // still fading - flag a refresh and wait for the next tick

        SCHED::KillAllUnlocked();                                        // clear any stray unlocked tasks
        DLOG_LED("T_DUAL_COLOR done, tvOn=[%d]", (int)TV::State.Status); // log completion
        if (!TV::State.Status) {                                          // TV is off - arm the auto-off timer
            SCHED::AddTask("T_DUAL_COLOR", "T_LEDS_TO_OFF", T_LEDS_TO_OFF, SCHED::Unit::MS,
                         SMOOTH_CHANGE_TICK_MS * 3, S_TO_MS(EE::Get(EE_OTHER_TO_OFF_TIME)), false); // arm the auto-off task
        }
        EE::WriteTime();                                                  // schedule the EEPROM write
        APP::updDeltaColors();                                            // push the final colours to the app
        memcpy(LED::State.TargetColor, LED::State.CurrentColor, LED_NUM_TOTAL * sizeof(CRGB)); // sync every target colour to the now-settled current colour
        HB::StartEffect(true, false, false);                             // resume HB's normal idle-effect loop
    }
}

/**
 * Random shake flicker, then settles into a dual-colour split and fades
 * up to the configured brightness.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — plays a random flicker then settles to dual colour as a side effect.
 */
void T_SHAKE_DUAL_COLOR(SCHED::TaskId taskId) {                    // random shake flicker then settles to dual colour
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                     // this task's private scratch state
    const int totalLeds = LED_NUM - LED_HB_NUM_FAKE;                    // total real (non-HB) LED count
    const int halfHb   = LED_HB_LEFT_NUM;                               // HB's real physical center, for the dual-colour split

    if (S.phase == 1) {                                                // flicker phase
        if (S.paramB < 20) {                                             // still within the flicker frame budget
            byte randR[2] = { (byte)random(256), (byte)random(256) };  // random red channel per side
            byte randG[2] = { (byte)random(256), (byte)random(256) };  // random green channel per side
            byte randB[2] = { (byte)random(256), (byte)random(256) };  // random blue channel per side

            uint8_t tvSide[LED_NUM];                                     // per-LED left(0)/right(1) side assignment
            for (int i = 0; i < LED_NUM; i++) tvSide[i] = 0;             // default every LED to the left side
            for (int i = 0; i < LED_TV_NUM; i++) {                       // assign the TV ring's own left/right split
                int ledIdx = TV(i);                                       // this TV pixel's real index
                tvSide[ledIdx] = (i < (LED_TV_NUM >> 1)) ? 0 : 1;        // first half left, second half right
            }

            for (int ledN = 0; ledN < totalLeds; ledN++) {                // walk every real (non-HB) LED
                int side = tvSide[ledN];                                  // this LED's assigned side
                setPixel(ledN, randR[side], randG[side], randB[side], LED::State.CurrentBrightness[ledN], false); // flicker it with that side's random colour
            }
            for (int i = 0; i < LED_HB_NUM; i++) {                        // walk every HB pixel
                int hIdx = HB(i);                                          // this pixel's real index
                int side = (i < halfHb) ? 0 : 1;                          // left half or right half
                setPixel(hIdx, randR[side], randG[side], randB[side], LED::State.CurrentBrightness[hIdx], false); // flicker it with that side's random colour
            }

            Show();                                                       // flag a pending refresh
            S.paramB++;                                                   // count this flicker frame
            SCHED::SetInterval(taskId, SCHED::Unit::MS, 50);              // fast flicker cadence
        } else {                                                          // flicker budget exhausted
            S.phase = 2; S.paramB = 0;                                    // move on to the settle phase
            SCHED::SetInterval(taskId, SCHED::Unit::MS, 1);               // run the next phase almost immediately
        }
        return;                                                          // done for this tick
    }

    if (S.phase == 2) {                                                // apply the real dual-colour split
        setDualColorMapping(
            LED::State.TargetColor[0].r, LED::State.TargetColor[0].g, LED::State.TargetColor[0].b,
            LED::State.TargetColor[1].r, LED::State.TargetColor[1].g, LED::State.TargetColor[1].b); // split every zone's stored colour left/right
        S.phase = 3;                                                     // move on to the fade-up phase
        SCHED::SetInterval(taskId, SCHED::Unit::MS, SMOOTH_CHANGE_TICK_MS); // schedule the fade-up tick cadence
        return;                                                          // done for this tick
    }

    if (S.phase == 3) {                                                // fade-up-to-target-brightness phase
        bool moving = false;                                             // true if any LED is still fading up
        const int brInc = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused
        const int hbTgtBr = getLuxBrightness(LED::State.StoredBrightness[LED_START_I_HB]); // HB's lux-compensated target brightness

        for (int i = 0; i < LED_NUM_TOTAL; i++) {                        // walk every physical LED
            int tarR, tarG, tarB, targetBr;                               // this pixel's resolved target colour/brightness
            if (i >= LED_START_I_HB && i < LED_START_I_HB + LED_HB_NUM) { // this is a real HB pixel
                const int hLocal = i - LED_START_I_HB;                    // HB-relative index
                const int side   = (hLocal < halfHb) ? 0 : 1;             // left half or right half
                tarR = LED::State.TargetColor[side].r;                    // target colour from that side's context
                tarG = LED::State.TargetColor[side].g;                // green target of this half
                tarB = LED::State.TargetColor[side].b;                // blue target of this half
                targetBr = hbTgtBr;                                        // HB's own target brightness
            } else {                                                      // main-strip pixel
                tarR = LED::State.StoredColor[i].r;                       // target colour from the just-split stored colour
                tarG = LED::State.StoredColor[i].g;                   // stored green of this LED
                tarB = LED::State.StoredColor[i].b;                   // stored blue of this LED
                targetBr = getLuxBrightness(LED::State.StoredBrightness[i]); // this LED's lux-compensated stored brightness
            }
            bool cC = TG_COLOR(i, tarR, tarG, tarB, brInc);              // step colour toward the target
            bool cB = TG_BRIGHTNESS(i, targetBr, brInc, false);          // step brightness toward the target
            if (cC || cB) {                                               // either channel moved
                setPixel(i, LED::State.CurrentColor[i].r, LED::State.CurrentColor[i].g, LED::State.CurrentColor[i].b, LED::State.CurrentBrightness[i], false); // repaint at the stepped state
                moving = true;                                            // still fading
            }
        }

        if (moving) { Show(); return; }                                  // still fading - flag a refresh and wait for the next tick

        SCHED::KillAllUnlocked();                                        // clear any stray unlocked tasks
        DLOG_LED("T_SHAKE_DUAL_COLOR done, tvOn=[%d]", (int)TV::State.Status); // log completion
        if (!TV::State.Status) {                                          // TV is off - arm the auto-off timer
            SCHED::AddTask("T_SHAKE_DUAL_COLOR", "T_LEDS_TO_OFF", T_LEDS_TO_OFF, SCHED::Unit::MS,
                         SMOOTH_CHANGE_TICK_MS * 3, S_TO_MS(EE::Get(EE_OTHER_TO_OFF_TIME)), false); // arm the auto-off task
        }
        EE::WriteTime();                                                  // schedule the EEPROM write
        APP::updDeltaColors();                                            // push the final colours to the app
        memcpy(LED::State.TargetColor, LED::State.CurrentColor, LED_NUM_TOTAL * sizeof(CRGB)); // sync every target colour to the now-settled current colour
        HB::StartEffect(true, false, false);                             // resume HB's normal idle-effect loop
    }
}

/**
 * Fades to black, restores the ambient background colours, then holds
 * for the configured ambient duration before either restarting the hold
 * or fully exiting ambient mode.
 *
 * @param taskId This task's own scheduler id.
 * @returns void — advances the ambient-mode state machine as a side effect.
 */
void T_AMBIENT_MODE_ON(SCHED::TaskId taskId) {                      // fades to black, restores ambient background, holds timer
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                     // this task's private scratch state
    const int phase = S.phase;                                          // current sub-phase
    const int inc = 1 /* was EE_OTHER_BR_CL_INC - now dead, see dynamicInc() */; // legacy step arg, now unused
    bool active = false;                                                 // true if any LED is still stepping this tick

    if (phase == 1 || phase == 3) {                                     // fade-to-black phase (1: entering, 3: hold timer elapsed, exiting)
        for (int i = 0; i < LED_NUM_TOTAL; i++) {                        // walk every physical LED
            if (LED::TG_BRIGHTNESS_ToCurrentColor(i, 0, inc, false)) active = true; // step brightness toward black
        }
        if (active) { LED::Show(); return; }                             // still fading - flag a refresh and wait for the next tick

        if (phase == 1) {                                                // finished fading to black on entry
            DLOG_LED("T_AMBIENT_MODE_ON phase 1->2 (faded to black, now restoring background)"); // log the transition
            S.phase = 2;                                                  // move on to restoring the ambient background
            SCHED::SetInterval(taskId, SCHED::Unit::MS, SMOOTH_CHANGE_TICK_MS); // schedule the restore-phase tick cadence
        } else {                                                          // finished fading to black on exit (hold timer elapsed)
            DLOG_LED("T_AMBIENT_MODE_ON exiting (timer elapsed)");        // log the exit
            APP::Am.Status = false;                                       // clear ambient mode
            MOTION::State.Status = motON;                                 // restore motion detection
            TV::State.Status = false;                                     // ensure TV state is clear
            SCHED::KillAllUnlocked();                                     // clear any stray unlocked tasks
            LED::setAll(0, 0, 0, 0);                                      // blank every LED
            LED::Show();                                                  // flag a pending refresh
            APP::updStatus("LED::T_AMBIENT_MODE_ON");                    // push the status change to the app
            APP::updDeltaColors();                                        // push the (now-black) colours to the app
            DIF::AutoOff();                                                // shut the diffuser off if no other source is active
        }
        return;                                                           // done for this tick
    }

    if (phase == 2) {                                                   // restoring the ambient background colours
        for (int i = 0; i < LED_NUM; i++) {                              // walk every logical LED
            const bool isHB = LED::IsHB(i);                              // whether this is the HB slot
            const int subLoop = isHB ? LED_HB_NUM : 1;                   // HB fans out to every real HB pixel
            const int targetBr = LED::getLuxBrightness(LED::State.AmbientBackgroundBrightness[i]); // this LED's lux-compensated ambient target
            for (int j = 0; j < subLoop; j++) {                          // walk every real pixel this LED fans out to
                const int idx = isHB ? LED::HB(j) : i;                    // resolve the real pixel index
                if (LED::TG_BRIGHTNESS(idx, targetBr, inc, false)) {      // step brightness toward the ambient target
                    LED::setPixel(idx, LED::State.AmbientBackgroundColor[i].r, LED::State.AmbientBackgroundColor[i].g, LED::State.AmbientBackgroundColor[i].b, LED::State.CurrentBrightness[idx], false); // repaint with the ambient colour
                    active = true;                                        // still stepping
                }
            }
        }

        if (active) { LED::Show(); return; }                             // still stepping - flag a refresh and wait for the next tick

        SCHED::KillAllUnlocked();                                     // the fade-in is complete
        DLOG_LED("T_AMBIENT_MODE_ON phase 2->3, background restored, holding"); // trace the phase change
        armAmbientHold("T_AMBIENT_MODE_ON", SMOOTH_CHANGE_TICK_MS);   // hold, then fade out
        APP::updStatus("LED::T_AMBIENT_MODE_ON");                        // push the status change to the app
        APP::updDeltaColors();                                            // push the restored colours to the app
    }
}

/**
 * Fades every LED to zero, then force-kills every task and blanks the
 * strip via ForceOffAndKillTasks() once fully faded.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — fades to zero then force-shuts-down as a side effect.
 */
void T_LEDS_TO_OFF(SCHED::TaskId taskId) {                          // fades all LEDs to zero then force-kills tasks
    (void)taskId;                                                       // unused parameter, silence the warning
    if (FadeAllToZero(1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */)) { // step every LED toward black
        Show();                                                          // still fading - flag a pending refresh
    } else {                                                             // every LED has reached black
        DLOG_LED("T_LEDS_TO_OFF done - all LEDs at 0");                 // log completion
        MOTION::State.Status = motON;                                    // restore motion detection
        APP::updStatus("LED::T_LEDS_TO_OFF");                           // push the status change to the app
        APP::updColors_Force();                                          // push a full colour sync
        ForceOffAndKillTasks("T_LEDS_TO_OFF");                          // clear targets, kill tasks, force-show the blanked strip
    }
}

/**
 * Resolves the display name of the LED zone a given logical index belongs to.
 *
 * @param i Logical LED index.
 * @returns The zone's display name.
 */
static const char* diagZoneName(int i) {                              // zone name of a pixel, for the reports
    if (i < LED_START_I_COM)  return "TV";                            // first zone
    if (i < LED_START_I_UCOM) return "COM";                           // second zone
    if (i < LED_START_I_BED)  return "UCOM";                          // third zone
    if (i < LED_START_I_LAMP) return "BED";                           // fourth zone
    if (i < LED_START_I_HB)   return "LAMP";                          // fifth zone
    return "HB";                                                      // everything after that is the HeartBeat strip
}

/**
 * Full per-pixel colour dump, run-length compressed (consecutive same-zone
 * pixels sharing an exact colour collapse to one line) so a solid-colour
 * strip prints as a handful of lines instead of LED_NUM_TOTAL of them.
 *
 * @param mode 0 = live CurrentColor/CurrentBrightness, 1 = in-flight TargetColor, 2 = ambient background.
 * @returns void — logs the compressed colour dump as a side effect.
 */
static void diagColorDump(int mode) {                                 // prints one colour table, equal neighbours merged (0 live, 1 target, 2 ambient)
    int i = 0;                                                          // scan cursor
    const int total = (mode == 2) ? LED_NUM : LED_NUM_TOTAL;            // ambient background is logical-LED sized, not physical-pixel sized
    while (i < total) {                                               // until every pixel is covered
        CRGB c; uint8_t br = 0;                                          // this run's starting colour/brightness
        if (mode == 0) { c = LED::State.CurrentColor[i];  br = LED::State.CurrentBrightness[i]; } // live colour and brightness
        else if (mode == 1) { c = LED::State.TargetColor[i]; }        // target colour, has no brightness
        else { c = LED::State.AmbientBackgroundColor[i]; br = LED::State.AmbientBackgroundBrightness[i]; } // ambient colour and brightness
        const char *zone = diagZoneName(i);                             // this run's zone
        int run = 1;                                                     // length of the matching-colour run starting at i
        while (i + run < total && strcmp(diagZoneName(i + run), zone) == 0) { // compare zone NAMES, not string-literal addresses
            CRGB c2; uint8_t br2 = 0;                                 // the neighbour to compare with
            if (mode == 0) { c2 = LED::State.CurrentColor[i + run]; br2 = LED::State.CurrentBrightness[i + run]; } // live colour and brightness of the neighbour
            else if (mode == 1) { c2 = LED::State.TargetColor[i + run]; } // target colour of the neighbour
            else { c2 = LED::State.AmbientBackgroundColor[i + run]; br2 = LED::State.AmbientBackgroundBrightness[i + run]; } // ambient colour and brightness of the neighbour
            if (c2.r != c.r || c2.g != c.g || c2.b != c.b || br2 != br) break; // run ends where colour/brightness stops matching
            run++;                                                    // identical, one pixel longer
        }
        if (run > 1) {                                                // several identical pixels
            APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", "Debug", "  [%d-%d] %s x%d = [%d,%d,%d] br=[%d]", // report one run of identical pixels
                i, i + run - 1, zone, run, c.r, c.g, c.b, br);
        } else {                                                      // a single pixel
            APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", "Debug", "  [%d] %s = [%d,%d,%d] br=[%d]", // report one single pixel
                i, zone, c.r, c.g, c.b, br);
        }
        i += run;                                                     // continue behind this run
    }
}

/**
 * Logs a bitmask (Selected/Changed, one bit per logical LED) as a compact
 * comma-separated index list instead of one line per LED. Public - reused
 * by EE::Debug() for its colour/ambient dirty bitmasks.
 *
 * @param label Section line label, e.g. "Selected" or "Dirty (colour)".
 * @param mask  Packed bitmask, one bit per logical LED index.
 * @returns void — logs the index list as a side effect.
 */
void DebugBitmaskLine(const char *label, const uint8_t *mask) {       // prints the LED numbers that are set in a bitmask
    char line[160]; int pos = 0; int count = 0;                        // build one CSV line
    for (int i = 0; i < LED_NUM; i++) {                               // every logical LED
        if (!BIT_TEST(mask, i)) continue;                             // bit not set, skip
        count++;                                                      // count it
        int n = snprintf(line + pos, sizeof(line) - pos, "%s%d", (pos > 0) ? "," : "", i); // append its number to the line
        if (n > 0 && (size_t)(pos + n) < sizeof(line)) pos += n;      // advance only if it fitted
    }
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", "Debug", "%s [%d]: %s", label, count, (count > 0) ? line : "(none)"); // report the collected LED list
}

/**
 * DIAG_HEALTH CAT_LED - logs this module's full state: wiring/zone
 * layout, live enable/dirty state, selection, pixel order (chunked), and
 * every colour buffer (compressed). Folds in the ambient-mode background
 * colour array too - it's LED::State's own field even though the
 * Am.Status toggle itself lives in namespace APP (see APP::Debug()).
 *
 * @returns void — logs the LED diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "==== LED  wiring ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Front pin [%d] back pin [%d] HB pin [%d]", LED_PIN_FRONT, LED_PIN_BACK, LED_PIN_HB); // report front pin, back pin, HB pin
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Zones TV:%d COM:%d UCOM:%d BED:%d LAMP:%d HB:%d", // report zones TV, COM, UCOM, BED, LAMP, HB
        LED_TV_NUM, LED_COM_NUM, LED_UCOM_NUM, LED_BED_NUM, LED_LAMP_NUM, LED_HB_NUM);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Logical [%d] physical total [%d]", LED_NUM, LED_NUM_TOTAL); // report logical, physical total
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Brightness max [%d] refresh [%d] ms", LED_BRIGHTNESS_MAX, LED_REFRESH_TIME); // report brightness max, refresh
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "FPS preset [%d] of [%d]", EE::Get(EE_OTHER_LED_FPS), LED_FPS_OPTIONS_TOTAL); // report frame rate preset of

    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "==== LED  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Enabled [%s] needs update [%s] delta mode [%s]", // report enabled, needs update, delta mode
        LED::State.Enabled ? "ON" : "OFF", LED::State.NeedsUpdate ? "ON" : "OFF", LED::State.DeltaMode ? "ON" : "OFF");
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Dirty pixels [%d] lux adapt factor [%d] %%", LED::getChangedCount(), LED::getLuxAdaptFactor()); // report dirty pixels, lux adapt factor
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Last update [%lu] ms ago last refresh [%lu] ms ago", // report last update, last refresh
        TimeNow - LED::State.LastUpdateTime, TimeNow - LED::State.LastRefreshTime);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "Stream colour [%d,%d,%d] brightness [%d]", // report stream colour, brightness
        LED::State.StreamColor.r, LED::State.StreamColor.g, LED::State.StreamColor.b, LED::State.StreamBrightness);

    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "==== LED  selection ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_APP, "LED", __func__, "Cached count [%d] cache dirty [%s]", APP::State.SelectedCount, APP::State.SelectedCacheDirty ? "ON" : "OFF"); // report cached count, cache dirty
    DebugBitmaskLine("Selected", LED::State.Selected);                // LEDs selected in the app

    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "==== LED  pixel order (main, 20/line) ===="); // section header
    {
        char line[128]; int pos = 0;                                  // text of one output line and its length
        for (int i = 0; i < LED_NUM - LED_HB_NUM_FAKE; i++) {         // every main LED
            int n = snprintf(line + pos, sizeof(line) - pos, "%s%d", (pos > 0) ? "," : "", LED::State.PixelOrder[i]); // append its number to the line
            if (n > 0 && (size_t)(pos + n) < sizeof(line)) pos += n;  // advance only if it fitted
            if ((i % 20) == 19 || i == (LED_NUM - LED_HB_NUM_FAKE - 1)) { // 20 numbers collected, or the last one
                APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "  [%d-%d]: %s", i - (i % 20), i, line); // report the collected line
                pos = 0; line[0] = '\0';                              // start an empty line
            }
        }
    }
    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "LED", __func__, "==== LED  pixel order (HB, 20/line) ===="); // section header
    {
        char line[128]; int pos = 0;                                  // text of one output line and its length
        for (int i = 0; i < LED_HB_NUM; i++) {                        // every HeartBeat pixel
            int n = snprintf(line + pos, sizeof(line) - pos, "%s%d", (pos > 0) ? "," : "", LED::State.HeartbeatOrder[i]); // append its number to the line
            if (n > 0 && (size_t)(pos + n) < sizeof(line)) pos += n;  // advance only if it fitted
            if ((i % 20) == 19 || i == (LED_HB_NUM - 1)) {            // 20 numbers collected, or the last one
                APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "LED", __func__, "  [%d-%d]: %s", i - (i % 20), i, line); // report the collected line
                pos = 0; line[0] = '\0';                              // start an empty line
            }
        }
    }

    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "==== LED  live colour (compressed) ===="); // section header
    diagColorDump(0);                                                 // table of the live colours
    APP::termMsgLog(APP_LOG_INF, APP_SRC_LED, "LED", __func__, "==== LED  target colour (compressed) ===="); // section header
    diagColorDump(1);                                                 // table of the target colours
    APP::termMsgLog(APP_LOG_INF, APP_SRC_AMBIENT, "LED", __func__, "==== LED  ambient background (compressed) ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_AMBIENT, "LED", __func__, "Hold time [%d] min", EE::Get(EE_OTHER_AMBIENT_MODE_TIME)); // report hold time
    diagColorDump(2);                                                 // table of the ambient colours
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "LED", __func__, "==== LED  dirty (pending EEPROM colour write) ===="); // section header
    DebugBitmaskLine("Dirty", LED::State.Changed);                    // LEDs whose colour the phone does not know yet
}

} // namespace LED
