#pragma once // include this header at most once per translation unit
// File: Strip.h
// Description: WS2812 rendering, effects, colour helpers. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's STRIP namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include "Types.h"                                                      // DnPayload/StripColor/StripMode shared types

namespace STRIP {                                                     // LED strip module

void applyDnPayload(const DnPayload &p);                                // apply turn-on payload (colours/effect/brightness/speed) to strip
const char* effectName(uint8_t ee);                                     // look up effect name string by index
void startOowAlert();                                                   // activate blue out-of-water chase alert
void startParfumBreathe();                                              // activate parfum random-colour breathing cue
void stripApplyDual(uint8_t r1, uint8_t g1, uint8_t b1, uint8_t r2, uint8_t g2, uint8_t b2); // set strip to dual static colour mode
void stripApplyEffectNext();                                            // advance to next animated effect
void stripApplyEffectSet(uint8_t n);                                    // set specific effect index (0=static)
void stripApplyStatic(uint8_t r, uint8_t g, uint8_t b);                // set strip to solid static colour
void stripOff();                                                        // turn strip fully off
uint8_t stripStatusCode();                                              // encode current strip mode/effect as status code
const char* stripStatusName(uint8_t code);                             // decode status code to display name
void tickStripEffect();                                                 // timed tick driving animated effect frames
void tickStripFade();                                                   // timed tick fading current colours toward targets
void tickStripOowChase();                                               // timed tick driving out-of-water chase
void tickStripParfumBreathe();                                          // timed tick driving parfum breathe effect
void tickStripWifiCue();                                                // timed tick driving WiFi-connecting rainbow cue

} // namespace STRIP
