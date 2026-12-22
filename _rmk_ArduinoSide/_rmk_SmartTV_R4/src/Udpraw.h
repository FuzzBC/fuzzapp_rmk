#pragma once                                                          // include this header only once per source file
/**
 * File: Udpraw.h
 * Description: Ambilight UDP stream receiver (Link B side, port 5568):
 *              drain queued packets to the newest, map RGB triplets
 *              straight onto the TV strip, smooth-fade the non-TV zones to
 *              match. Ported 1:1 from _FuZzAPP_SmartTV_R4.ino's UDPRAW
 *              namespace (~387 lines).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for the fade-sync task

namespace UDPRAW {                                                      // ambilight UDP stream subsystem namespace

void Setup();                                                           // opens the UDP socket, resets stream state
void Loop();                                                            // drains queued packets to the newest, applies it to the TV strip
void T_UDPRAW_SET_COLOR(SCHED::TaskId taskId);                         // smooth-fades non-TV zones to match the streamed colour
void End(bool handover = true);                                        // stops the stream, optionally handing zones back to their prior source
void Init();                                                            // one-time socket/state initialisation, called from Setup()
void UdpSet();                                                          // applies the currently-decoded packet to the LED buffer

void Debug();                                                           // DIAG_HEALTH CAT_UDPRAW - logs this module's full state, see Diag.cpp

} // namespace UDPRAW
