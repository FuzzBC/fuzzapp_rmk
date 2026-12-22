#pragma once // include this header at most once per translation unit
// File: Globals.h
// Description: extern declarations for every module-level state variable,
//              mirroring the SmartTV DEF.h convention (00_PLAN.md SS2.2/SS2.3: real
//              module boundaries via file/extern discipline, not just namespace
//              cosmetics). All defined once in Globals.cpp. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's GLOBALS section - same names, same meaning.
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types
#include <ESP8266WiFi.h>                                                // WiFiServer/WiFiClient/WiFi types
#include <WiFiUdp.h>                                                    // WiFiUDP type for the Link A socket
#include <Adafruit_NeoPixel.h>                                          // Adafruit_NeoPixel WS2812 driver type
#include "Types.h"                                                       // DnPayload/StripColor/StripMode/etc. shared types
// Angle-bracket include on purpose - resolved via a --library search path
// added at compile time, same pattern this repo already uses for the shared
// WiFiCredentials.h (see AGENTS.md). This is what makes arduino-cli compile
// _rmk_Shared's .cpp files (protocol_opcodes.cpp, Frame.cpp) as part of the
// build too, not just find the headers - a quoted relative include would
// only satisfy the preprocessor and leave every Proto:: symbol undefined at
// link time.
#include <protocol_opcodes.h>                                           // shared Link A protocol codec (Proto::Opcode/AckResult/etc.)
// Must come before the #ifdef DIF_DEBUG_VERBOSE below - see Test.h's
// comment on this exact bug class (a header can't check a macro it hasn't
// included the definition of yet - every .cpp that includes only Globals.h,
// not the DEF.h directly, depends on this for vlogMsg() to be consistent).
#include "../_rmk_Diffuser_DEF.h"                                       // defines DIF_DEBUG_VERBOSE, gating the vlogMsg() macro below

// -- Telnet ------------------------------------------------------
extern WiFiServer  g_telnetSrv;                                         // Telnet console TCP server
extern WiFiClient  g_telnetCli;                                         // currently connected Telnet client, if any
extern LineBuffer  g_telnetBuf;                                       // current incoming Telnet line

// -- UDP (Link A) --------------------------------------------------
extern WiFiUDP    g_udp;                                                // Link A UDP socket
extern IPAddress  g_udpSenderIP;                                        // sender IP of the most recently received UDP packet
extern uint8_t    g_udpRxBuf[];                                         // receive buffer for incoming UDP packets

// -- Loop task timestamps -------------------------------------------
extern unsigned long g_tWifi;                                           // last time tickWifi() ran
extern unsigned long g_tLed;                                            // last time tickLed() ran
extern unsigned long g_tBuzzer;                                         // last time tickBuzzer() ran
extern unsigned long g_tUsage;                                          // last time tickUsageAccum() ran

// -- Virtual MODE button one-shot state --------------------------------
extern bool          g_modePinPending;                                  // true while the MODE pin is being held low for a press
extern unsigned long g_modeReleaseMs;                                   // absolute time to release the MODE pin back to input

// -- Buzzer detection --------------------------------------------------
extern int           g_buzBaseline;                                     // calibrated resting ADC baseline
extern float         g_buzEnv;                                          // envelope-follower current value
extern bool          g_buzToneActive;                                   // true while a beep tone is currently detected as active
extern unsigned long g_buzLastEndMs;                                    // time the most recent beep ended, for burst-gap timing
extern unsigned long g_buzTotalCount;                                   // lifetime count of detected beeps
extern uint8_t       g_buzBurst;                                        // count of beeps in the current (not-yet-finalized) burst
extern uint8_t       g_buzQuiet;                                        // consecutive quiet-sample counter, for tone-end confirmation

// -- Diffuser virtual mirror -----------------------------------------
extern bool    g_powered;                                               // whether the diffuser is considered powered on
extern uint8_t g_mode;                                                  // current tracked mode, 0 (off) through MODE_MAX

// -- Force-shutdown lock -------------------------------------------------
// Set by DIFFUSER_FORCE_SHUTDOWN (app "force shutdown" option): shuts the
// diffuser down immediately and blocks every mode-changing command
// (DIFFUSER_TURN_ON, DIFFUSER_PARFUM_START) with AckResult::BLOCKED until a
// plain DIFFUSER_SHUTDOWN is received - see ProtoLink.cpp's dispatch().
extern bool    g_forceShutdown;                                       // true while the app keeps the diffuser switched off

// -- Out-of-water detection ---------------------------------------------
extern unsigned long g_powerOnMs;                                       // time the diffuser was last powered on, for fast-shutdown detection
extern bool          g_outOfWater;                                      // true once an out-of-water condition has been confirmed

// -- Usage tracking / refill estimation ------------------------------
extern uint32_t      g_usageAccumSec;                                   // accumulated mode-weighted usage seconds since the last refill
extern float         g_usageFracSec;                                    // sub-second remainder carried across accumulation ticks
extern unsigned long g_usageLastTickMs;                                 // last time tickUsageAccum() ran, for elapsed-time computation
extern unsigned long g_usageLastSaveMs;                                 // last time usage state was actually saved to EEPROM
extern unsigned long g_usageLastCheckMs;                                // last time a periodic EEPROM checkpoint was checked
extern uint32_t      g_usageLastSavedAccumSec;                          // accumulator value as of the last save, for dirty-checking
extern uint32_t      g_refillHistory[];                                 // ring buffer of past refill-cycle durations, in seconds
extern uint8_t       g_refillHistoryCount;                              // number of valid entries currently in the history ring buffer
extern uint8_t       g_refillHistoryNext;                               // next ring-buffer slot to write on the next finalized cycle
extern uint32_t      g_totalRefillCount;                                // lifetime count of finalized refill cycles

// -- Mode sequenced targeting ------------------------------------------
extern bool    g_modePending;                                           // true while a MODE press is in flight, awaiting buzzer confirmation
extern unsigned long g_modePendMs;                                      // time the current pending press started, for its confirm timeout
extern bool    g_modeTargetActive;                                      // true while a multi-step mode-target sequence is in progress
extern uint8_t g_modeTarget;                                            // the mode this sequence is driving toward
extern bool    g_modeTargetWraps;                                       // true if reaching the target requires wrapping through OFF

// -- Unsolicited-shutdown auto-recovery --------------------------------
extern bool          g_shutdownCmdPending;                              // true while an explicitly requested shutdown press is in flight
extern bool          g_shutdownRetried;                                 // true once the one-shot out-of-water auto-retry has been consumed
extern bool          g_haveLastDn;                                      // true once a valid last turn-on payload exists to retry/restart with
extern uint8_t       g_lastDnMode;                                      // the mode from the most recent turn-on request
extern DnPayload     g_lastDnPayload;                                   // the strip payload from the most recent turn-on request

// -- Deferred UDP status replies ----------------------------------------
extern UdpStatusReplyMode g_udpStatusReplyMode;                        // which deferred status reply (if any) is currently pending
extern IPAddress          g_udpDeferredIP;                              // requester the pending deferred reply is owed to (0.0.0.0 = use latest sender)

// -- WiFi connect/reconnect self-test sequence ---------------------------
extern WifiSeqPhase  g_seqPhase;                                        // current phase of the post-connect calibration sequence
extern unsigned long g_seqNextMs;                                       // time the next calibration step is due
extern uint8_t       g_seqModeAttempts;                                 // count of calibration press attempts made so far

// -- Non-blocking WiFi connect/reconnect strip cue -----------------------
extern bool          g_wifiConnecting;                                  // true while a non-blocking WiFi connect attempt is in progress
extern unsigned long g_wifiConnNextMs;                                  // time the next connecting-cue progress tick is due
extern bool          g_coldBoot;                                        // true only until the first successful connect of this power-on cycle

// -- Out-of-water "Dn while dry" strip alert ------------------------------
extern bool          g_oowAlertActive;                                  // true while the blue out-of-water chase alert is active

// -- Parfum mode ----------------------------------------------------------
extern bool          g_parfumActive;                                    // true while a timed parfum window is running
extern unsigned long g_parfumEndMs;                                     // absolute time the active parfum window expires
extern uint16_t      g_parfumSetMin;                                    // configured duration of the active parfum window, in minutes
extern ParfumPendingKind g_parfumPendingKind;                          // kind of command (if any) queued behind the active window
extern uint8_t           g_parfumPendingMode;                          // queued turn-on request's target mode
extern DnPayload         g_parfumPendingPayload;                       // queued turn-on request's strip payload
extern bool              g_parfumHavePrevDn;                           // true if a prior mode/payload was captured to revert to
extern uint8_t           g_parfumPrevMode;                             // mode active right before the parfum window started
extern DnPayload         g_parfumPrevPayload;                          // strip payload active right before the parfum window started

// -- RGB strip (WS2812 x10) mirror ----------------------------------------
extern Adafruit_NeoPixel g_strip;                                       // the WS2812 strip driver instance
extern StripColor  g_stripCur[];                                        // each LED's current (rendered) colour
extern StripColor  g_stripTgt[];                                        // each LED's target colour, faded toward over time
extern StripMode   g_stripMode;                                         // which rendering mode currently owns the strip
extern uint8_t     g_animEffect;                                        // currently selected animated effect index (0-7)
extern uint8_t     g_animPhase;                                         // shared animation phase counter, advanced every effect frame
extern StripColor  g_effectBase1;                                       // primary seed/base colour for effects and static/dual modes
extern StripColor  g_effectBase2;                                       // secondary seed/base colour, used in dual-colour modes
extern bool        g_effectDual;                                        // true if the current payload/effect is dual-colour
extern uint8_t     g_stripBrightness;                                   // current brightness scale, 0-255
extern uint8_t     g_effectTickMs;                                      // current animated-effect frame period, in milliseconds
extern uint8_t     g_parfumBreatheLevel;                                // current fill level of the parfum breathe animation
extern int8_t      g_parfumBreatheDir;                                  // current fill/drain direction of the parfum breathe animation
extern StripColor  g_parfumBreatheColor;                                // current colour of the parfum breathe animation
extern const uint8_t PARFUM_BREATHE_ORDER[];                           // LED fill order used by the parfum breathe animation

// -- Protocol (Link A) ack state - set by ProtoLink::dispatch() -------------
// g_ackResult is Proto::AckResult (see protocol_opcodes.h) - replaces the
// old local ACK_OK/ACK_CLAMPED/... defines so this stays in lockstep with
// the single opcode-table source of truth. enum class, not a plain uint8_t,
// so a stray assignment of an unrelated int can't compile silently.

extern Proto::AckResult g_ackResult;                                    // result code to report in the ACK for the current frame

#ifdef DIF_DEBUG_VERBOSE                                              // detailed log compiled in
    #define vlogMsg(...)  LOG::logMsg(__VA_ARGS__)                     // verbose builds: route through the normal tagged logger
#else                                                                 // detailed log compiled out
    #define vlogMsg(...)  do { } while (0)                              // non-verbose builds: compile away to nothing
#endif                                                                // end of the build choice
