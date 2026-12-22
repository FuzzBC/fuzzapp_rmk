#pragma once                                                          // include this header only once per source file
/**
 * File: DifLink.h
 * Description: Link A binary protocol client (port 8439, talks to the
 *              rewritten Diffuser). Adapted from _FuZzAPP_SmartTV_R4.ino's
 *              DIF namespace (~920 lines) onto _rmk_Shared's generated
 *              codec (protocol_opcodes.h) + Frame.h - see 01_PROTOCOL.md.
 *              Same non-blocking async-send state machine as the original
 *              (avoids freezing loop() during a Dual-Color-spam burst), now
 *              framing binary DIFFUSER_* opcodes instead of ASCII
 *              "Dn"/"Ds"/"Dp" strings; same relay-pending queue so
 *              AppLink.cpp can defer an app-side ACK until the diffuser
 *              actually answers a forwarded command.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <Arduino.h>                                                    // core Arduino types
#include <protocol_opcodes.h>                                           // Proto::AckResult, DIFFUSER_* opcodes
#include "Scheduler.h"                                                  // SCHED::TaskId for the periodic check tasks
#include "Globals.h"   // DIF_Colorx                                    // shared diffuser colour payload struct

namespace DIF {                                                         // diffuser link subsystem namespace

void Setup();                                                           // opens the UDP socket, resets link state
void Loop();                                                            // services incoming diffuser frames
void TickAsyncSend();   // call every loop() iteration - advances the staged send // drives the non-blocking async-send state machine
void UdpSet();                                                          // applies a freshly-decoded diffuser status frame to state

void StatusCheck(SCHED::TaskId taskId);                                 // periodic diffuser status poll task
void IdleCheck(SCHED::TaskId taskId);                                   // periodic idle/liveness check task

uint8_t ActiveModeSetting();   // EE_DIF_MODE_* for the active source, or 0xFF // resolves which EE_DIF_MODE_* setting currently owns the diffuser
void AutoOn(uint8_t eeModeSetting, const DIF_Colorx *colorOverride = NULL); // turns the diffuser on for a given auto-trigger source
void AutoOff();                                                         // turns the diffuser off if no other source is still active
void PushLiveIfActive(const DIF_Colorx *colorOverride = NULL);         // re-pushes the current colour if the diffuser is already on

void TurnOn(uint8_t mode, uint8_t effect, const DIF_Colorx *colorOverride = NULL); // sends an explicit turn-on command
void Shutdown();                                                        // sends an explicit shutdown command
void ForceShutdown();                                                   // sends the shutdown-and-lock command (app's "force shutdown" option)
void Parfum(uint16_t minutes, uint8_t mode);                           // sends a timed parfum-release command
void ParfumCancel();                                                    // cancels an in-progress parfum release
void ManualRefill();                                                    // sends a manual refill-cycle command
void RequestStatus(bool verbose = true);                               // requests a fresh status frame from the diffuser
void RequestHistory();                                                  // requests the diffuser's event history
void RemoveHistoryEntry(uint8_t index, uint8_t relayAppSeq);           // requests removal of one history entry, relayed to the app on ACK

// Relay bookkeeping - AppLink.cpp arms relayAppSeq (0xFF = none) before
// calling one of the command functions above, so this command's eventual
// ACK is forwarded to that app seq instead of being dropped on the floor.
void ArmRelay(uint8_t appSeq);                                          // arms the pending relay target for the next outgoing command
bool IsAppSeqPending(uint8_t appSeq);                                   // true if the given app sequence id is still awaiting a relayed ACK
void FlushPending(Proto::AckResult result);                             // resolves every pending relay entry with the given result

const char* getEffectName(uint8_t effect);                              // human-readable name for a diffuser effect id
const char* getModeName(uint8_t mode);                                  // human-readable name for an EE_DIF_MODE_* value
const char* getStripStatusName(uint8_t status);                         // human-readable name for a diffuser strip status value

void Debug();                                                           // DIAG_HEALTH CAT_DIF - logs this module's full state, see Diag.cpp

} // namespace DIF
