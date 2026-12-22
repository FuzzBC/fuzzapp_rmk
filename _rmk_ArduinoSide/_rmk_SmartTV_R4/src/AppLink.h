#pragma once                                                          // include this header only once per source file
/**
 * File: AppLink.h
 * Description: Link B binary protocol (port 8472 UDP, MQTT fallback),
 *              talks to the phone app / _rmk_TestMode. Adapted from
 *              _FuZzAPP_SmartTV_R4.ino's APP namespace (~2220 lines) onto
 *              _rmk_Shared's generated codec (protocol_opcodes.h) +
 *              Frame.h - see 01_PROTOCOL.md. Same shape as the Diffuser's
 *              ProtoLink.cpp: dispatch(opcode,payload,len) + dirty-gated
 *              telemetry senders, now on the app-facing side. The
 *              ASCII-specific plumbing (HexByte/HexNibble, the 'LK'
 *              delta-colour sub-protocol, termMsgLog's '*' envelope) is
 *              gone - TELEM_COLOR_SYNC/LOG opcodes carry the same
 *              information as native binary fields instead.
 *
 *              Stays namespace APP (not a new "AppLink" namespace) - every
 *              other already-ported module
 *              (Led/Tv/Motion/Lisens/Udpraw/Eeprom/Net/...) calls
 *              APP::updStatus()/updDeltaColors()/updColors_Force()/
 *              updLux()/Notify_Saved()/termMsgLog()/Am/Ard/State directly,
 *              matching the original's own namespacing; splitting the
 *              wire-protocol code into this file doesn't change which
 *              namespace it lives in, same as TV's state (Globals.h) and
 *              behaviour (Tv.cpp) sharing `namespace TV`.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <Arduino.h>                                                    // core Arduino types
#include <protocol_opcodes.h>                                           // Proto::AckResult, opcode constants
#include "Scheduler.h"                                                  // (transitively required by usage sites)

namespace APP {                                                         // phone-app protocol link subsystem namespace

void Setup();                                                           // opens the UDP socket, resets link state
void Loop();                                                            // services incoming UDP frames
void TickColorSync(uint32_t now);   // rate-matched delta colour flush, call every loop() // drains the pending delta-colour queue at its configured rate
// Live-monitor (SET_LIVE_MONITOR/TELEM_LIVE_MONITOR) needs no equivalent
// Tick*() entry point - it self-schedules via a normal SCHED:: task once
// armed (see AppLink.cpp), same as every other periodic subsystem.

// Entry point for a fully-received binary frame's payload, called by both
// UDP's own Loop() and MQTT::Dispatch() - both transports carry identical
// v1 frame bytes (01_PROTOCOL.md SS5).
void dispatchFrame(const uint8_t *data, int len, uint8_t transport);   // decodes and routes one complete frame to its opcode handler

void UdpSet();                                                          // applies a freshly-decoded UDP command to state
void RefreshSelectedCache();                                            // rebuilds the cached list of currently-selected LED indices

// -- telemetry push (dirty-gated, same shape as the original's upd*() family) --
void updStatus(const char *by);                                        // pushes a full status telemetry frame, tagged with its caller
void updSettings();                                                     // pushes every settings-table value to the app
void updColors_Force();                                                 // pushes a full (non-delta) colour sync
void updDeltaColors();                                                  // pushes only the LEDs flagged changed since the last sync
bool updLux();                                                          // pushes the current lux reading if it changed
void Notify_Saved(uint8_t result);                                     // notifies the app that a save/EEPROM write completed

void termMsgLog(uint8_t level, uint8_t source, const char *ns, const char *func, const char *format, ...); // formats and sends one log line over the LOG opcode
void sendWelcomeBanner(const char *channel);                            // sends the one-time welcome banner on a fresh connection

Proto::AckResult SaveMqttCredentials(const char *user, const char *pass); // validates and persists a candidate MQTT credential pair

// -- diffuser relay bridge (called from DifLink.cpp) --
void RelayDiffuserAck(uint8_t appSeq, Proto::AckResult result);        // forwards a diffuser command's ACK result to the waiting app sequence id
void RelayDiffuserHistory(const uint8_t *payload, size_t len);         // forwards a diffuser history payload to the app
void RelayDiffuserStatus(const uint8_t *payload, size_t len);          // forwards a diffuser status payload to the app (only on forced_shutdown change - see handleStatus())

int getFreeRam();                                                       // returns the current free-RAM estimate, for diagnostics

void Debug();                                                           // DIAG_HEALTH CAT_APP - logs this module's full state, see Diag.cpp

} // namespace APP
