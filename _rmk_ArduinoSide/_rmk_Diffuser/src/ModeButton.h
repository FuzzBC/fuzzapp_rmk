#pragma once // include this header at most once per translation unit
// File: ModeButton.h
// Description: virtual MODE button state machine. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's MODE namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include "Types.h"                                                      // DnPayload/UdpStatusReplyMode shared types

namespace MODE {                                                      // MODE button driver module

void armStatusReply(UdpStatusReplyMode mode);                         // arm the deferred status reply for the current requester
void applyModeAdvance();                                              // advance virtual mode one step (power on/increment/shutdown)
void applyModeTargetAdvance();                                          // advance mode then continue toward target
void applyShutdown();                                                   // set powered-off state, blank strip unless passing through
void clearPendingStatusReply();                                         // clear deferred UDP status-reply flag
bool cmdDiffuserOn(uint8_t m, const DnPayload &p, bool isWaterRetry = false); // apply strip payload and drive mode to target
bool cmdModeTarget(uint8_t t);                                          // request mode change/shutdown, start button-press sequence
void continueModeTarget();                                              // press button or finish once target mode reached
const char* modeName(uint8_t m);                                        // look up mode display name by index
void pulseModeRaw(unsigned long dur);                                   // drive MODE pin low for given duration
void pulseModeShort();                                                  // drive MODE pin low for short (normal) press
void sendPendingStatusReply(UdpStatusReplyMode mode);                  // send deferred status reply if mode matches
void tickModeTimeout();                                                  // detect pending mode-press buzzer-confirm timeout
void tickWaitingOn();                                                 // start a turn-on that waited for a shutdown to finish
void tickPinRelease();                                                   // release MODE pin back to input after hold duration

} // namespace MODE
