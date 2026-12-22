#pragma once                                                          // include this header only once per source file
/**
 * File: Led.h
 * Description: Zone index mapping, pixel buffer ops, change tracking, lux
 *              compensation, and the generic LED transition tasks. Ported
 *              from _FuZzAPP_SmartTV_R4.ino's LED namespace (~1467 lines).
 *
 *              TASK.Phase/ParamA/ParamB -> per-task Scratch: every
 *              transition task below takes SCHED::TaskId and binds
 *              `SCHED::Scratch &S = SCHED::ScratchFor(id);` as its first
 *              line, then uses S.phase/S.paramA/S.paramB where the
 *              original used the single shared global
 *              TASK.Phase/ParamA/ParamB - see Scheduler.h's header comment
 *              for why (00_PLAN.md SS1/SS9 R14, the #1 fragility fix).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <Arduino.h>                                                    // core Arduino types
#include "Scheduler.h"                                                  // SCHED::TaskId for every transition task below

struct CRGB {                                                           // minimal packed 8-bit RGB colour triplet
    uint8_t r, g, b;                                                     // red, green, blue channel bytes

    /**
     * Default-constructs a black (0,0,0) colour.
     *
     * @returns A CRGB with every channel zeroed.
     */
    CRGB() : r(0), g(0), b(0) {}                                        // zero-initialise every channel

    /**
     * Constructs a colour from explicit channel values.
     *
     * @param _r Red channel value.
     * @param _g Green channel value.
     * @param _b Blue channel value.
     * @returns A CRGB holding the given channel values.
     */
    CRGB(uint8_t _r, uint8_t _g, uint8_t _b) : r(_r), g(_g), b(_b) {}   // copy each argument into its channel
};
struct CHSV {                                                           // minimal packed 8-bit hue/saturation/value colour triplet
    uint8_t h, s, v;                                                     // hue, saturation, value channel bytes

    /**
     * Default-constructs a black (h=0,s=0,v=0) colour.
     *
     * @returns A CHSV with every channel zeroed.
     */
    CHSV() : h(0), s(0), v(0) {}                                        // zero-initialise every channel

    /**
     * Constructs a colour from explicit channel values.
     *
     * @param _h Hue channel value.
     * @param _s Saturation channel value.
     * @param _v Value (brightness) channel value.
     * @returns A CHSV holding the given channel values.
     */
    CHSV(uint8_t _h, uint8_t _s, uint8_t _v) : h(_h), s(_s), v(_v) {}   // copy each argument into its channel
};

namespace LED {                                                         // core LED rendering/animation engine namespace

// -- zone index helpers --------------------------------------------------
uint16_t TV(uint8_t i);                                                 // maps a TV-zone-relative index to its global LED index
uint16_t COM(uint8_t i);                                                // maps a COM-zone-relative index to its global LED index
uint16_t UCOM(uint8_t i);                                               // maps a UCOM-zone-relative index to its global LED index
uint16_t BED(uint8_t i);                                                // maps a BED-zone-relative index to its global LED index
uint16_t LAMP(uint8_t i);                                               // maps a LAMP-zone-relative index to its global LED index
uint16_t HB(uint16_t i);                                                // maps an HB-zone-relative index to its global LED index
bool IsHB(int l);                                                       // true if the given global index falls within the HB range
bool IsSelected(int l);                                                 // true if the given global index is currently selected

// -- setup / refresh -------------------------------------------------------
void Setup();                                                           // inits strips, shuffles pixel order arrays, schedules refresh
void Refresh(SCHED::TaskId id);                                         // scheduled refresh, gated by FPS/UDPRAW
void Refresh(uint32_t now);   // hardware-push overload, called directly from loop()
void Show();                                                            // flags NeedsUpdate for next refresh cycle
void ForceOffAndKillTasks(const char *killTag);                        // clears targets, blanks buffer, kills tasks, force-shows

// -- core pixel ops ----------------------------------------------------------
// Gamma-corrects every write, no exceptions needed: the one path that
// genuinely must track raw stream colour without any curve applied -
// UDPRAW::Loop()'s per-frame TV strip pixels - never calls this at all,
// it writes via H_writeStripPixel() directly. Everything that does reach
// setPixel(), including UDPRAW's own COM/BED/LAMP/HB fade-toward-
// StreamColor task, is steering toward a derived/averaged colour like any
// other effect, so it gets the same correction as everything else.
void setPixel(int p, int r, int g, int b, int brVal, bool s);          // writes gamma-corrected pixel, tracks change/state
void setAll(int r, int g, int b, int br);                              // sets every LED to given colour/brightness
void Select(int l, bool state);                                        // sets/clears one LED's selection bit
bool TG_Step(uint8_t &current, uint8_t target, uint8_t inc);           // steps one byte value toward target by inc
bool TG_BRIGHTNESS(int led, int brVal, uint8_t inc, bool lisensReset = true); // steps brightness, caller renders
bool TG_BRIGHTNESS_ToTargetColor(int led, int brVal, uint8_t inc, bool lisensReset = true); // steps brightness, renders with the target colour
bool TG_BRIGHTNESS_ToCurrentColor(int led, int brVal, uint8_t inc, bool lisensReset = true); // steps brightness, renders with the current colour
bool TG_BRIGHTNESS_ToStoredColor(int led, int brVal, uint8_t inc, bool lisensReset = true); // steps brightness, renders with the stored colour
bool TG_COLOR(int led, int r, int g, int b, int inc, bool lisensReset = true); // steps LED's CurrentColor toward target RGB
bool TG_TEMPCOLOR(int led, int r, int g, int b, int inc, bool lisensReset = true); // steps LED's TargetColor toward target RGB
bool FadeAllToZero(uint8_t brInc);                                      // fades every LED's brightness to zero

// -- zone colour helpers --------------------------------------------------
void setRandomColor(bool z);                                            // sets EE_TV_RANDOM_COLOR_START flag
void UDPRAW_SetColor(int r, int g, int b, int br);                     // sets non-TV zones to stream colour, persists
void MOTION_SetColor(int r, int g, int b, int br);                     // sets motion zone colour, persists to EEPROM
void setDualColorMapping(uint8_t r1, uint8_t g1, uint8_t b1, uint8_t r2, uint8_t g2, uint8_t b2); // splits every zone left/right into two stored colours
void setColorToSelected(uint8_t r, uint8_t g, uint8_t b);              // sets TargetColor for every selected LED
void setBrightnessToSelected(uint8_t br);                              // sets StoredBrightness for every selected LED
void getHarmoniousPair(CHSV &outA, CHSV &outB);                        // generates two hue-offset harmonious random colours
uint32_t getRandomColor();                                              // generates a distance-filtered random packed RGB colour
void HsvToRgb(uint8_t h, uint8_t &r, uint8_t &g, uint8_t &b);          // converts hue byte to RGB triplet

// -- lux compensation -------------------------------------------------------
uint8_t getLuxBrightness(int b);                                        // maps raw brightness through lux offset table
uint16_t getLuxAdaptFactor();                                           // returns current lux level as speed-scaling factor
uint16_t getLuxAdaptDelay(uint16_t del);                                // scales a delay value by the lux adaptation factor
uint16_t getLuxAdaptInc(uint16_t inc);                                  // scales an increment value by the lux adaptation factor

// -- change tracking (delta sync) --------------------------------------------
void MarkChanged(int ledIdx);                                          // flags one LED as changed for delta sync
void MarkChangedRange(int start, int end);                             // flags a range of LEDs as changed for delta sync
uint8_t getChangedCount();                                              // counts LEDs currently marked changed
bool IsChanged(int ledIdx);                                            // checks if LED index is marked changed

// -- HB helpers --------------------------------------------------------------
int HB_GetBaseBr();                                                     // returns lux-compensated HB base brightness, capped
void HB_SetAll(uint8_t r, uint8_t g, uint8_t b, uint8_t br, bool show = false); // sets every HB pixel to given colour/brightness
void HB_SetFromPreColor(uint8_t br, bool show = false);                // sets every HB pixel from its TargetColor at given brightness
void HB_SetPixelFromPreColor(int i, uint8_t br);                       // sets one HB pixel from its TargetColor

// -- strip buffer plumbing ----------------------------------------------------
void H_writeStripPixel(int gIdx, uint8_t r, uint8_t g, uint8_t b);     // writes raw RGB to correct physical strip buffer
CRGB H_readStripPixel(int gIdx);                                       // reads raw RGB from correct physical strip buffer
bool ShouldRefresh(uint32_t now);                                      // checks if refresh is due per FPS cap
uint16_t getFpsLimitMs();                                               // returns configured LED refresh interval in ms
void shuffleArray(uint8_t *array, int size);                           // Fisher-Yates shuffles a byte array

// -- diagnostics ---------------------------------------------------------------
void Debug();                                                           // DIAG_HEALTH CAT_LED - logs this module's full state, see Diag.cpp
void DebugBitmaskLine(const char *label, const uint8_t *mask);        // logs a per-LED bitmask as a compact index list - shared with EE::Debug()

// -- motion zone helpers (shared by Motion.cpp's effects) ---------------------
int MotionZoneCount(int z);                                             // returns pixel count for motion zone id
uint16_t MotionZonePixel(int z, uint16_t i);                           // maps motion zone+index to global LED index

// -- transition tasks ----------------------------------------------------------
void T_LUX_BR_CHANGE(SCHED::TaskId id);                                 // steps every LED brightness toward fresh lux target
void T_SMOOTH_CHANGE(SCHED::TaskId id);                                 // fades selected LEDs' colour or brightness toward target
void T_DUAL_COLOR(SCHED::TaskId id);                                    // fades to black then applies dual-colour split
void T_SHAKE_DUAL_COLOR(SCHED::TaskId id);                              // random shake flicker then settles to dual colour
void T_AMBIENT_MODE_ON(SCHED::TaskId id);                               // fades to black, restores ambient background, holds timer
void T_LEDS_TO_OFF(SCHED::TaskId id);                                   // fades all LEDs to zero then force-kills tasks

// -- state (extern, defined in Globals.cpp - see Globals.h) -------------------

} // namespace LED
