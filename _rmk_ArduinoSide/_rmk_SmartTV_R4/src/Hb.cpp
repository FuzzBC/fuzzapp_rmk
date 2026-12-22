/**
 * File:        Hb.cpp
 * Description: HeartBeat (HB) LED idle-effect engine - the real,
 *              on-strip counterpart to the Android app's
 *              HBEffectSimulator.java local preview (same 14 effect
 *              algorithms, same math, mirrored 1:1 - see that file's
 *              header for why the app can't just receive these live).
 *              Owns the effect dispatcher (T_EFFECT_HB), all 14 idle
 *              effect implementations, and the start/stop lifecycle
 *              (StartEffect/EndTask) that (re)arms the active effect as
 *              a repeating scheduler task per the EE_HB_EFFECT setting.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Hb.h"                                                      // this file's own declarations
#include "Globals.h"                                                 // HB::State, shared board state
#include "Led.h"                                                     // LED::setPixel/Show/HB()/TG_BRIGHTNESS/HsvToRgb etc.
#include "Eeprom.h"                                                  // EE::Get()
#include "Udpraw.h"                                                  // UDPRAW::State.Status (ambilight guard)
#include "AppLink.h"                                                 // APP::Am.Status (ambient mode guard)
#include "Debug.h"                                                   // DLOG_HB/DLOGV_HB macros
#include <math.h>                                                     // sinf()
#include <string.h>                                                   // strcmp()

namespace HB {                                                       // HeartBeat LED idle-effect engine namespace

/**
 * Effect dispatcher: reads the configured idle effect index and calls
 * the matching handler, or self-kills if the index is out of range
 * (effect disabled or invalid).
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — dispatches to the active handler as a side effect.
 */
void T_EFFECT_HB(SCHED::TaskId taskId) {                            // dispatches the active HB idle effect by EE index
    int hbEffIdx = EE::Get(EE_HB_EFFECT);                             // configured idle effect index
    DLOGV_HB("tick, effect index [%d]", hbEffIdx);                    // verbose log of this tick's effect index
    if (hbEffIdx > 0 && hbEffIdx <= EFFECT_HANDLERS_COUNT) {          // valid effect index
        EFFECT_HANDLERS[hbEffIdx - 1](taskId);                        // dispatch to the matching handler (0-based table)
    } else {                                                           // effect disabled or out of range
        SCHED::KillId(taskId);                                        // stop this task entirely
    }
}

/**
 * Effect 1 - moving 3-pixel white highlight across the strip.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_1_WhiteMove(SCHED::TaskId taskId) {                // effect 1: moving 3-pixel white highlight
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num     = LED_HB_NUM;                                   // total virtual HB pixel count
    const int rawHbBr = LED::State.StoredBrightness[LED_START_I_HB]; // configured HB base brightness
    int dotBr = LED::getLuxBrightness(rawHbBr) * 2;                  // lux-compensated dot brightness, boosted 2x
    if (dotBr > 255) dotBr = 255;                                     // clamp to the valid range
    const int bgBr = LED::getLuxBrightness(rawHbBr);                 // lux-compensated background brightness

    if (S.phase <= 1) {                                               // travel phase
        S.phase = 1;                                                  // stay in the travel phase
        const int d1 = S.paramA;                                      // current dot position
        for (int i = 0; i < num; i++) {                                // walk every virtual pixel
            int p = LED::HB(i);                                       // resolve this virtual index to a real pixel
            if (i == d1 || i == d1 + 1 || i == d1 + 2) {               // this pixel is inside the moving dot
                LED::setPixel(p, 255, 255, 255, dotBr, false);         // paint it white at the boosted brightness
            } else {                                                    // outside the dot
                LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, bgBr, false); // paint the base colour
            }
        }
        LED::Show();                                                   // push this frame to the strip

        if (d1 >= num) {                                                // dot reached the end of the strip
            S.phase = 2;                                                // enter the pause phase
            SCHED::SetInterval(taskId, SCHED::Unit::MS, random(5000, 10000)); // long randomized pause
        } else {                                                        // still traveling
            S.paramA++;                                                 // advance the dot by one pixel
            SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
        }
    } else if (S.phase == 2) {                                        // pause phase
        S.paramA = 0;                                                  // reset the dot to the start
        S.phase = 1;                                                   // return to the travel phase
        SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
    }
}

/**
 * Effect 2 - sine-wave pulse mimicking a heartbeat.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_2_Heartbeat(SCHED::TaskId taskId) {                // effect 2: sine-wave heartbeat pulse
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int  num     = LED_HB_NUM;                                  // total virtual HB pixel count
    const bool dual    = EE::Get(EE_HB_DUAL_COLOR);                  // whether HB dual-colour is configured
    const int  baseLux = LED::HB_GetBaseBr();                         // lux-adapted base brightness
    int        curBr   = baseLux;                                     // this frame's brightness, default resting level
    int        animationAngle = S.paramA;                              // current angle within the beat's sine sweep

    if (S.phase == 0 && animationAngle == 0) HB::State.Phase = random(2, 5); // roll how many beats this cycle plays

    if (S.phase < HB::State.Phase) {                                  // still beating
        float angle = animationAngle * ((float)PI / 180.0f);          // degrees to radians, single precision (the FPU has no double)
        curBr = baseLux + (int)(baseLux * sinf(angle));               // swell above the base level
    }

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int p   = LED::HB(i);                                          // resolve this virtual index to a real pixel
        int ref = (dual && i >= LED_HB_LEFT_NUM) ? LED::UCOM(1)        // right arm, split at HB's real physical center
                : (dual                    ? LED::UCOM(0)
                                           : LED_START_I_HB);          // resolve the color source: right half, left half, or solid
        LED::setPixel(p, LED::State.StoredColor[ref].r, LED::State.StoredColor[ref].g, LED::State.StoredColor[ref].b, curBr, false); // paint this pixel
    }
    LED::Show();                                                       // push this frame to the strip

    if (S.phase < HB::State.Phase) {                                   // still beating
        animationAngle += 20;                                          // advance the sweep angle
        if (animationAngle >= 180) {                                   // one beat finished
            animationAngle = 0;                                         // reset the sweep angle
            S.phase++;                                                  // count this beat
            SCHED::SetInterval(taskId, SCHED::Unit::MS, random(60, 150)); // brief pause before the next beat
        } else {                                                         // still mid-sweep
            SCHED::SetInterval(taskId, SCHED::Unit::MS, 15);            // fast sweep step within a beat
        }
    } else {                                                            // all beats for this cycle finished
        S.phase = 0; animationAngle = 0;                                // reset for the next cycle's beat count roll
        SCHED::SetInterval(taskId, SCHED::Unit::MS, random(1500, 4500)); // long pause between heartbeat cycles
    }

    S.paramA = animationAngle;                                         // persist the advanced angle for the next tick
}

/**
 * Effect 3 - sine-pulse on a randomly selected segment of the strip.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_3_RandomFade(SCHED::TaskId taskId) {               // effect 3: sine-pulse on a random strip segment
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int inc   = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused by TG_BRIGHTNESS
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) {                                              // starting a fresh band
        S.paramA = 1;                                                  // mark as started
        S.paramB = 0;                                                  // reset the sweep angle
        int wide = random(3, 26);                                      // random band width
        int pos  = random(0, num - wide);                              // random band position
        S.phase = (pos << 8) | wide;                                   // pack position+width into one field
    }

    const int pos   = S.phase >> 8;                                    // unpack the band's position
    const int wide  = S.phase & 0xFF;                                  // unpack the band's width
    float angle = S.paramB * ((float)PI / 180.0f);                    // degrees to radians, single precision
    int curBr = (int)(maxBr * sinf(angle));                           // half sine: fade in, then out

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        bool isPart = (i >= pos && i < pos + wide);                    // is this pixel inside the band
        int  tgtBr  = isPart ? curBr : 0;                               // target brightness for this pixel
        int  p      = LED::HB(i);                                      // resolve this virtual index to a real pixel
        LED::TG_BRIGHTNESS(p, tgtBr, inc, false);                      // step this pixel's brightness toward the target
        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, LED::State.CurrentBrightness[p], false); // paint at its current stepped brightness
    }
    LED::Show();                                                       // push this frame to the strip

    S.paramB += 4;                                                    // advance the sweep angle
    if (S.paramB >= 180) {                                              // sweep completed (half sine cycle)
        S.paramB = 0;                                                   // reset the sweep angle
        int nWide = random(3, 26);                                      // roll a new band width
        int nPos  = random(0, num - nWide);                             // roll a new band position
        S.phase = (nPos << 8) | nWide;                                  // pack the new band into S.phase
        SCHED::SetInterval(taskId, SCHED::Unit::MS, random(100, 400));  // brief pause before the next band
    } else {                                                             // sweep still in progress
        SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
    }
}

/**
 * Effect 4 - moving dark shadow window travelling across the strip.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_4_TravelingShadow(SCHED::TaskId taskId) {          // effect 4: traveling dark shadow band
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int inc   = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness
    const int minBr = (maxBr * 40) / 100;                              // dimmed brightness inside the shadow

    if (S.paramA == 0) {                                              // starting a fresh pass
        S.paramA = 1;                                                  // mark as started
        S.phase  = random(5, 50);                                      // random shadow width
        S.paramB = 0;                                                  // reset the travel position
    }

    const int shadowWidth = S.phase;                                  // this pass's shadow width
    const int shadowPos   = S.paramB - shadowWidth;                   // leading edge of the shadow

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        bool isShadow = (i >= shadowPos && i < shadowPos + shadowWidth); // is this pixel inside the shadow
        int  tgtBr    = isShadow ? minBr : maxBr;                      // target brightness for this pixel
        int  p        = LED::HB(i);                                    // resolve this virtual index to a real pixel
        LED::TG_BRIGHTNESS(p, tgtBr, inc, false);                      // step this pixel's brightness toward the target
        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, LED::State.CurrentBrightness[p], false); // paint at its current stepped brightness
    }
    LED::Show();                                                       // push this frame to the strip

    S.paramB++;                                                        // advance the shadow's travel position
    if (S.paramB > num + shadowWidth) {                                 // shadow has fully exited the strip
        S.paramA = 0;                                                   // arm a fresh pass next tick
        SCHED::SetInterval(taskId, SCHED::Unit::MS, random(2000, 5000)); // long pause before the next pass
    } else {                                                             // still traveling
        SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
    }
}

/**
 * Effect 5 - ripple expanding outward from a random drop centre.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_5_ExpandingRaindrops(SCHED::TaskId taskId) {       // effect 5: expanding raindrop ripple
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int inc   = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) {                                              // starting a fresh drop
        S.phase  = random(0, num);                                     // random drop center
        S.paramB = 0;                                                  // reset the ripple radius
        S.paramA = 1;                                                  // mark as started
    }

    const int dropCenter = S.phase;                                   // this drop's center pixel

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int dist  = abs(i - dropCenter);                                // distance from the drop center
        int tgtBr = 0;                                                  // default: dark outside the ripple
        if (dist <= S.paramB) {                                         // within the current ripple radius
            int dropFade = maxBr - (dist * (maxBr / 10));               // brightness fades with distance
            tgtBr = (dropFade < 0) ? 0 : dropFade;                      // clamp to non-negative
        }
        int p = LED::HB(i);                                            // resolve this virtual index to a real pixel
        LED::TG_BRIGHTNESS(p, tgtBr, inc, false);                      // step this pixel's brightness toward the target
        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, LED::State.CurrentBrightness[p], false); // paint at its current stepped brightness
    }
    LED::Show();                                                       // push this frame to the strip

    S.paramB++;                                                        // expand the ripple radius
    if (S.paramB > 10) {                                                // ripple has fully expanded
        S.paramA = 0;                                                   // arm a fresh drop next tick
        SCHED::SetInterval(taskId, SCHED::Unit::MS, random(200, 800));  // brief pause before the next drop
    } else {                                                             // still expanding
        SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
    }
}

/**
 * Effect 6 - animated flowing colour palette wipe.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_6_Colors(SCHED::TaskId taskId) {                   // effect 6: flowing 8-stop palette wipe
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) {                                              // first tick - initialize
        S.paramA = 1;                                                  // mark as initialized
        S.paramB = 0;                                                  // reset the wipe position
        S.phase  = 0;                                                  // reset the palette scroll position

    }

    const int colorCount = 8, totalScale = colorCount * 256;           // palette stop count and total cycle scale

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int p   = LED::HB(i);                                          // resolve this virtual index to a real pixel
        int pos = (i * 60 - S.phase) % totalScale;                     // this pixel's position within the palette cycle
        if (pos < 0) pos += totalScale;                                 // wrap negative positions back into range

        int idx1     = pos >> 8;                                        // first palette stop index
        int idx2     = (idx1 + 1) % colorCount;                         // second (next) palette stop index
        int fraction = pos & 0xFF;                                      // interpolation fraction between the two stops

        byte r1 = (byte)(idx1 * 31 + 50);                                // first stop's generated red
        byte g1 = (byte)(idx1 * 77 + 100);                               // first stop's generated green
        byte b1 = (byte)(idx1 * 133);                                    // first stop's generated blue
        byte r2 = (byte)(idx2 * 31 + 50);                                // second stop's generated red
        byte g2 = (byte)(idx2 * 77 + 100);                               // second stop's generated green
        byte b2 = (byte)(idx2 * 133);                                    // second stop's generated blue

        byte r = (r1 * (255 - fraction) + r2 * fraction) >> 8;          // interpolated red channel
        byte g = (g1 * (255 - fraction) + g2 * fraction) >> 8;          // interpolated green channel
        byte b = (b1 * (255 - fraction) + b2 * fraction) >> 8;          // interpolated blue channel

        LED::setPixel(p, r, g, b, (i <= S.paramB) ? maxBr : 0, false); // paint, only lit up to the current wipe position
    }
    LED::Show();                                                       // push this frame to the strip

    if (S.paramB < num) S.paramB++;                                    // advance the wipe position until full
    S.phase += 12;                                                     // advance the palette scroll position
    if (S.phase >= totalScale) S.phase = 0;                            // wrap the palette scroll position

    SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
}

/**
 * Effect 7 - shooting star with a random-length fading tail.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_7_ShootingStarRandom(SCHED::TaskId taskId) {       // effect 7: fading-tail shooting star
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num    = LED_HB_NUM;                                    // total virtual HB pixel count
    const int maxLen = num >> 1;                                       // maximum possible tail length
    const int maxBr  = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) {                                              // starting a fresh star
        S.paramA = 1;                                                  // mark as started
        S.paramB = 0;                                                  // reset travel position
        HB::State.Phase = random(5, maxLen + 1);                       // random tail length for this pass
    }

    const int tailLen = HB::State.Phase;                               // this pass's tail length

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int p     = LED::HB(i);                                        // resolve this virtual index to a real pixel
        int tgtBr = 0;                                                  // default: dark outside the tail
        if (i <= S.paramB && i > S.paramB - tailLen) {                  // pixel falls within the tail
            int dist          = S.paramB - i;                           // distance behind the star's head
            int totalDrop     = (maxBr * 60) / 100;                     // total brightness drop across the tail
            int intensityDrop = (dist * totalDrop) / (tailLen - 1);     // proportional brightness drop
            tgtBr = maxBr - intensityDrop;                              // apply the drop
            if (tgtBr < 0) tgtBr = 0;                                   // clamp to non-negative
        }
        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, tgtBr, false); // paint this pixel
    }
    LED::Show();                                                       // push this frame to the strip

    S.paramB++;                                                        // advance the star's head position
    if (S.paramB > num + tailLen) {                                     // star has fully exited the strip
        S.paramA = 0;                                                   // arm a fresh star next tick
        SCHED::SetInterval(taskId, SCHED::Unit::MS, random(1000, 3000)); // pause before the next star
    } else {                                                             // still traveling
        SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
    }
}

/**
 * Effect 8 - random single-pixel colour burst sparkles.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_8_RandomSparklingPop(SCHED::TaskId taskId) {       // effect 8: single random-pixel colour flash
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num     = LED_HB_NUM;                                   // total virtual HB pixel count
    const int inc     = 1 /* was EE_TV_ON_BR_CL_INC - now dead, TG_COLOR/TG_BRIGHTNESS ignore this and compute their own dynamic step */; // legacy step arg, now unused
    const int baseLux = LED::HB_GetBaseBr();                          // lux-adapted base brightness

    if (S.paramA == 0) {                                              // starting a fresh flash
        S.phase  = random(0, num);                                     // random flash pixel
        S.paramB = random(0, 7);                                        // random palette index for this flash
        S.paramA = 1;                                                   // mark as started
    }

    static const uint8_t sparkColors[7][3] = {                         // preset rainbow palette for the flash
        {255,   0,   0}, {  0, 255,   0}, {  0,   0, 255}, {255, 255,   0}, // red, green, blue, yellow
        {255,   0, 255}, {  0, 255, 255}, {255, 255, 255},            // magenta, cyan, white
    };

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int p = LED::HB(i);                                            // resolve this virtual index to a real pixel
        if (i == S.phase) {                                             // this pixel is the current flash
            const uint8_t *c = sparkColors[S.paramB];                   // this flash's rolled palette color
            LED::TG_BRIGHTNESS(p, 255, inc, false);                    // step toward full brightness
            LED::setPixel(p, c[0], c[1], c[2], LED::State.CurrentBrightness[p], false); // paint the flash color at its current stepped brightness
        } else {                                                        // background pixel
            LED::TG_BRIGHTNESS(p, baseLux, inc, false);                 // step toward the base brightness
            LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, LED::State.CurrentBrightness[p], false); // paint the base colour
        }
    }
    LED::Show();                                                       // push this frame to the strip

    if (LED::State.CurrentBrightness[LED::HB(S.phase)] >= LED_BRIGHTNESS_MAX) { // the pop reached full brightness (the scale ends at LED_BRIGHTNESS_MAX, the old limit of 250 was never reached)
        S.paramA = 0;                                                   // arm a fresh flash next tick
        SCHED::SetInterval(taskId, SCHED::Unit::MS, random(50, 200));  // brief pause before the next flash
    } else {                                                             // still stepping up to full brightness
        SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
    }
}

/**
 * Effect 9 - subtle random per-pixel twinkle on a static colour base.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_9_GlidingAurora(SCHED::TaskId taskId) {            // effect 9: slow shimmering brightness jitter
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num     = LED_HB_NUM;                                   // total virtual HB pixel count
    const int baseLux = LED::HB_GetBaseBr();                          // lux-adapted base brightness

    if (S.paramA == 0) {                                              // first tick - initialize the base level
        LED::HB_SetFromPreColor(baseLux, false);                       // paint the entire strip at the base colour/brightness
        S.paramA = 1;                                                  // mark as initialized
    }

    for (int j = 0; j < 3; j++) {                                      // jitter 3 random pixels this tick
        int i       = random(0, num);                                  // pick a random pixel
        int p       = LED::HB(i);                                      // resolve to a real pixel
        int twinkBr = constrain(baseLux + random(-30, 30), 0, 255);    // jitter its brightness slightly
        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, twinkBr, false); // paint the jittered pixel
    }

    LED::HB_SetPixelFromPreColor(random(0, num), baseLux);            // occasionally snap one pixel back to full base

    LED::Show();                                                       // push this frame to the strip
    SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
}

/**
 * Effect 10 - Matrix-style glitch: dim ambient glow with random bright blocks.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_10_TheGlitchMatrix(SCHED::TaskId taskId) {         // effect 10: jumping bright glitch block
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) S.paramA = 1;                                  // mark as initialized (nothing else to init)

    LED::HB_SetFromPreColor(maxBr / 20, false);                       // paint the entire strip at a dim ambient level

    const int blockStart = random(0, num);                             // random glitch block start
    const int blockSize  = random(1, 5);                                // random glitch block size, 1-4
    for (int j = 0; j < blockSize; j++) {                               // paint the block bright
        int idx = blockStart + j;                                       // this block pixel's virtual index
        if (idx < num) {                                                 // still within the strip
            int p = LED::HB(idx);                                        // resolve to a real pixel
            LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, maxBr, false); // paint it at full brightness
        }
    }
    LED::Show();                                                       // push this frame to the strip

    int baseSpeed   = EE::Get(EE_HB_EFFECT_SPEED);                     // live configured speed
    int randomDelay = constrain(baseSpeed + random(-10, 50), 10, 32767); // jittered delay around the base speed
    SCHED::SetInterval(taskId, SCHED::Unit::MS, randomDelay);          // apply the jittered delay
}

/**
 * Effect 11 - flowing colour plasma with per-pixel brightness jitter.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_11_StochasticPlasma(SCHED::TaskId taskId) {        // effect 11: per-pixel stochastic brightness drift
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) {                                              // first tick - initialize
        S.paramA = 1;                                                  // mark as initialized
        S.phase  = random(0, 256);                                     // random starting hue offset
    }

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int p   = LED::HB(i);                                          // resolve to a real pixel
        int cur = LED::State.CurrentBrightness[p];                     // this pixel's current brightness
        int rS  = random(0, 100);                                       // random roll driving the drift direction
        int nBr = (rS > 85) ? cur + 10 : (rS < 15) ? cur - 10 : cur;   // drift up, down, or hold
        nBr = constrain(nBr, maxBr / 5, maxBr);                        // clamp into a visible range

        uint8_t h = (uint8_t)(S.phase - (i * 2));                      // this pixel's hue, scrolling over time
        uint8_t r, g, b;                                                 // resolved RGB channels
        LED::HsvToRgb(h, r, g, b);                                      // convert the hue to RGB
        LED::setPixel(p, r, g, b, nBr, false);                          // paint this pixel
    }
    LED::Show();                                                       // push this frame to the strip

    S.phase++;                                                         // advance the hue scroll position
    SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
}

/**
 * Effect 12 - Matrix digital rain: brightness values fall down the strip.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_12_DigitalRain(SCHED::TaskId taskId) {             // effect 12: shifting digital-rain drops
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    for (int i = num - 1; i > 0; i--) {                                // shift every pixel's brightness down by one
        int p     = LED::HB(i);                                        // this pixel's real index
        int pPrev = LED::HB(i - 1);                                     // the pixel one step up the strip
        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b,
                     LED::State.CurrentBrightness[pPrev], false);      // adopt the upstream pixel's current brightness
    }

    int  firstP = LED::HB(0);                                          // the strip's first virtual pixel, real index
    uint8_t b   = (random(0, 100) > 92) ? maxBr : 0;                   // occasionally inject a fresh bright drop at the top
    LED::setPixel(firstP, LED::State.TargetColor[firstP].r, LED::State.TargetColor[firstP].g, LED::State.TargetColor[firstP].b, b, false); // paint the top pixel

    LED::Show();                                                       // push this frame to the strip
    SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
}

/**
 * Effect 13 - two interfering sine waves creating a dual-pulse pattern.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_13_DualPulse(SCHED::TaskId taskId) {               // effect 13: two opposing blended sine waves
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int num   = LED_HB_NUM;                                     // total virtual HB pixel count
    const int maxBr = LED::HB_GetBaseBr();                            // lux-adapted base brightness

    if (S.paramA == 0) { S.paramA = 1; S.phase = 0; }                 // initialize on first tick

    const float phase1 = (float)S.phase *  0.10f;                     // first wave's phase
    const float phase2 = (float)S.phase * -0.08f;                     // second wave's phase, opposite direction

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int p  = LED::HB(i);                                            // resolve to a real pixel
        int ri = (num - 1 - i);                                         // reversed index, for the opposing wave

        float waveA = sinf(phase1 + (ri * 0.5f)) * 0.5f + 0.5f;       // first travelling wave, 0-1
        float waveB = sinf(phase2 + (ri * 0.3f)) * 0.5f + 0.5f;       // second wave, running the other way
        int   br    = (int)((waveA + waveB) * 0.5f * maxBr);           // blended brightness
        if (br > maxBr) br = maxBr;                                     // clamp to the maximum

        LED::setPixel(p, LED::State.TargetColor[p].r, LED::State.TargetColor[p].g, LED::State.TargetColor[p].b, br, false); // paint this pixel
    }

    LED::Show();                                                       // push this frame to the strip
    S.phase++;                                                         // advance both waves' phase
    SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
}

/**
 * Effect 14 - smooth rainbow spectrum with full-strip breathing pulse.
 *
 * @param taskId This effect's scheduler task id.
 * @returns void — paints one frame and reschedules itself as a side effect.
 */
void T_EFFECT_HB_14_RainbowWavePulse(SCHED::TaskId taskId) {        // effect 14: breathing envelope + scrolling hue
    SCHED::Scratch &S = SCHED::ScratchFor(taskId);                   // this task's private scratch state
    const int  num    = LED_HB_NUM;                                   // total virtual HB pixel count
    const int  maxBr  = LED::HB_GetBaseBr();                          // lux-adapted base brightness

    if (S.paramA == 0) S.paramA = 1;                                  // mark as initialized

    float envAngle = (float)S.phase * ((float)PI / 90.0f);            // position in the breathing cycle, radians
    float envelope = 0.35f + 0.65f * (sinf(envAngle) * 0.5f + 0.5f);  // breathing envelope, 0.35-1.0
    int   envBr    = (int)(maxBr * envelope);                         // envelope-scaled brightness
    if (envBr < 1) envBr = 1;                                          // never fully dark

    uint8_t hueOffset = (uint8_t)(S.paramB & 0xFF);                   // scrolling hue offset for this frame

    for (int i = 0; i < num; i++) {                                    // walk every virtual pixel
        int     p = LED::HB(i);                                        // resolve to a real pixel
        uint8_t h = (uint8_t)(hueOffset + (i * 255 / num));            // hue varies smoothly across the strip
        uint8_t r, g, b;                                                 // resolved RGB channels
        LED::HsvToRgb(h, r, g, b);                                      // convert the hue to RGB
        LED::setPixel(p, r, g, b, envBr, false);                       // paint this pixel
    }
    LED::Show();                                                       // push this frame to the strip

    S.phase = (S.phase + 1) % 180;                                     // advance and wrap the envelope angle
    S.paramB++;                                                         // advance the scrolling hue offset
    SCHED::SetInterval(taskId, SCHED::Unit::MS, EE::Get(EE_HB_EFFECT_SPEED)); // live per-tick speed from settings
}

/**
 * Kills the active HB effect task, if any.
 *
 * @returns void — stops the active effect task as a side effect.
 */
void EndTask() {                                                     // kills the active HB effect task
    if (HB::State.TaskID == SCHED::TASK_ID_NONE) return;              // no active effect task
    DLOG_HB("ending task id [%d]", (int)HB::State.TaskID);            // log the stop
    if (strcmp(SCHED::TaskName(HB::State.TaskID), "T_EFFECT_HB") == 0) SCHED::KillId(HB::State.TaskID); // the slot may belong to another task by now, only end our own
    HB::State.TaskID = SCHED::TASK_ID_NONE;                            // clear the tracked task id
}

/**
 * Registers the currently-configured HB idle effect as a repeating
 * scheduler task, per EE_HB_EFFECT/EE_HB_EFFECT_SPEED. No-op while
 * Ambilight/UDPRAW or Ambient Mode owns the strip.
 *
 * @param silent Unused (kept for call-site symmetry with other Start functions).
 * @param reset  True to reset the beat-count phase for a fresh cycle.
 * @param fast   True to start immediately; false adds a randomized 2-5s delay.
 * @returns void — registers the effect task as a side effect.
 */
void StartEffect(bool silent, bool reset, bool fast) {              // registers the HB effect task per EE settings
    (void)silent;                                                      // unused parameter, silence the warning
    if (UDPRAW::State.Status || APP::Am.Status) return;                // Ambilight/UDPRAW or Ambient Mode owns HB right now

    if (reset) HB::State.Phase = 0;   // fresh cycle - the task's own Scratch resets itself on registration
    DLOG_HB("starting effect [%d] reset=[%d] fast=[%d]", EE::Get(EE_HB_EFFECT), (int)reset, (int)fast); // log the start

    EndTask();                                                        // never run two effects on the same pixels
    const uint8_t speed = EE::Get(EE_HB_EFFECT_SPEED);                // configured frame time, ms
    HB::State.TaskID = SCHED::AddTask("HB_StartEffect", "T_EFFECT_HB", T_EFFECT_HB, SCHED::Unit::MS, // register the effect loop
                                      speed ? speed : 1, fast ? 0 : random(2000, 5000), false); // 0 would register a one-shot and freeze the effect after a single frame
}

const EffectHandler EFFECT_HANDLERS[] = {                            // effect-id-to-handler lookup table, 0-based (id 1 -> index 0)
    T_EFFECT_HB_1_WhiteMove, T_EFFECT_HB_2_Heartbeat, T_EFFECT_HB_3_RandomFade, // effects 1-3
    T_EFFECT_HB_4_TravelingShadow, T_EFFECT_HB_5_ExpandingRaindrops, T_EFFECT_HB_6_Colors, // effects 4-6
    T_EFFECT_HB_7_ShootingStarRandom, T_EFFECT_HB_8_RandomSparklingPop, T_EFFECT_HB_9_GlidingAurora, // effects 7-9
    T_EFFECT_HB_10_TheGlitchMatrix, T_EFFECT_HB_11_StochasticPlasma, T_EFFECT_HB_12_DigitalRain, // effects 10-12
    T_EFFECT_HB_13_DualPulse, T_EFFECT_HB_14_RainbowWavePulse,        // effects 13-14
};
const int EFFECT_HANDLERS_COUNT = sizeof(EFFECT_HANDLERS) / sizeof(EFFECT_HANDLERS[0]); // number of entries in the handler table

/**
 * DIAG_HEALTH CAT_HB - logs this module's full state: wiring, EE-backed
 * settings, and the shared effect-engine scratch (Phase/ParamA/TaskID).
 *
 * @returns void — logs the HB diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "==== HEARTBEAT  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "Pin [%d] pixels [%d]", LED_PIN_HB, LED_HB_NUM); // report pin, pixels

    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "==== HEARTBEAT  settings ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "Effect [%d] of [%d] speed [%d]", // report effect of, speed
        EE::Get(EE_HB_EFFECT), EFFECT_HANDLERS_COUNT, EE::Get(EE_HB_EFFECT_SPEED));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "Dual colour [%s] brightness [%d] TV-on effect [%d]", // report dual colour, brightness, TV-on effect
        EE::Get(EE_HB_DUAL_COLOR) ? "ON" : "OFF", EE::Get(EE_HB_BRIGHTNESS), EE::Get(EE_TV_ON_HB_EFF));

    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "==== HEARTBEAT  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_HB, "HB", __func__, "Phase [%d] param A [%d] base brightness [%d] task id [%d]", // report phase, param A, base brightness, task id
        HB::State.Phase, HB::State.ParamA, LED::HB_GetBaseBr(), (int)HB::State.TaskID);
}

} // namespace HB
