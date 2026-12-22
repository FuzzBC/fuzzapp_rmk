// File: Globals.cpp
// Description: single definition point for every module-level state variable
//              declared extern in Globals.h. Ported 1:1 from
//              _FuZzAPP_Diffuser.ino's GLOBALS section - same names, same meaning,
//              same initial values.
// Author: FuzzBC
// Date: 2026-08-27
#include "Globals.h"                                                     // this file's own extern declarations
#include "../_rmk_Diffuser_DEF.h"                                        // compile-time constants (TELNET_PORT, UDP_BUF_SIZE, ...)

WiFiServer  g_telnetSrv(TELNET_PORT);                                   // Telnet console TCP server, bound to the configured port
WiFiClient  g_telnetCli;                                                 // currently connected Telnet client (starts unconnected)
LineBuffer  g_telnetBuf;                                              // current incoming Telnet line, starts empty

WiFiUDP    g_udp;                                                         // Link A UDP socket
IPAddress  g_udpSenderIP(0, 0, 0, 0);                                   // sender IP of the most recent UDP packet, starts unset
uint8_t    g_udpRxBuf[UDP_BUF_SIZE];                                    // receive buffer for incoming UDP packets

unsigned long g_tWifi   = 0;                                             // last time tickWifi() ran
unsigned long g_tLed    = 0;                                             // last time tickLed() ran
unsigned long g_tBuzzer = 0;                                             // last time tickBuzzer() ran
unsigned long g_tUsage  = 0;                                             // last time tickUsageAccum() ran

bool          g_modePinPending  = false;                                // no MODE press in flight at boot
unsigned long g_modeReleaseMs   = 0;                                    // no scheduled release time yet

int           g_buzBaseline    = 512;                                   // placeholder baseline until setup() calibrates the real one
float         g_buzEnv         = 0.0f;                                  // envelope-follower starts at zero
bool          g_buzToneActive  = false;                                 // no tone active at boot
unsigned long g_buzLastEndMs   = 0;                                     // no beep has ended yet
unsigned long g_buzTotalCount  = 0;                                     // lifetime beep count starts at zero
uint8_t       g_buzBurst       = 0;                                     // no burst in progress at boot
uint8_t       g_buzQuiet       = 0;                                     // quiet-sample counter starts at zero

bool    g_powered      = true;                                          // diffuser is assumed powered at boot
uint8_t g_mode         = 1;                                              // assumed at mode 1 (CONT) at boot

bool    g_forceShutdown = false;                                         // not locked at boot

unsigned long g_powerOnMs   = 0;                                        // set properly once setup() knows the boot time
bool          g_outOfWater  = false;                                    // not out of water at boot

uint32_t      g_usageAccumSec     = 0;                                  // usage accumulator starts at zero (overwritten by EEPROM load)
float         g_usageFracSec      = 0.0f;                               // sub-second remainder starts at zero
unsigned long g_usageLastTickMs   = 0;                                  // set properly once setup() seeds the tick timers
unsigned long g_usageLastSaveMs   = 0;                                  // set properly once setup() seeds the tick timers
unsigned long g_usageLastCheckMs  = 0;                                  // set properly once setup() seeds the tick timers
uint32_t      g_usageLastSavedAccumSec = 0;                             // no save has happened yet
uint32_t      g_refillHistory[REFILL_HISTORY_SIZE] = {0};             // history ring buffer starts empty (overwritten by EEPROM load)
uint8_t       g_refillHistoryCount = 0;                                 // no history entries at boot (overwritten by EEPROM load)
uint8_t       g_refillHistoryNext  = 0;                                 // ring-buffer write cursor starts at zero
uint32_t      g_totalRefillCount   = 0;                                 // lifetime refill count starts at zero (overwritten by EEPROM load)

bool    g_modePending      = false;                                     // no press pending at boot
unsigned long g_modePendMs = 0;                                         // no pending-press start time yet
bool    g_modeTargetActive = false;                                     // no mode-target sequence active at boot
uint8_t g_modeTarget       = 1;                                          // placeholder target, unused while inactive
bool    g_modeTargetWraps  = false;                                     // no wrap needed while inactive

bool          g_shutdownCmdPending = false;                             // no shutdown request in flight at boot
bool          g_shutdownRetried    = false;                             // retry allowance starts unconsumed
bool          g_haveLastDn         = false;                             // no last turn-on payload recorded yet
uint8_t       g_lastDnMode         = 1;                                 // placeholder mode, unused until g_haveLastDn is true
DnPayload     g_lastDnPayload      = {};                                // zero-initialized placeholder payload

UdpStatusReplyMode g_udpStatusReplyMode = UDP_STATUS_NONE;             // no deferred reply pending at boot
IPAddress          g_udpDeferredIP(0, 0, 0, 0);                         // no deferred-reply requester recorded at boot

WifiSeqPhase  g_seqPhase        = SEQ_NONE;                            // calibration sequence not yet started at boot
unsigned long g_seqNextMs       = 0;                                    // no scheduled step time yet
uint8_t       g_seqModeAttempts = 0;                                    // no calibration attempts made yet

bool          g_wifiConnecting   = false;                               // no connection attempt in progress at boot
unsigned long g_wifiConnNextMs   = 0;                                   // no scheduled cue tick time yet
bool          g_coldBoot         = true;                                // this is the first connect of the power-on cycle

bool          g_oowAlertActive   = false;                               // out-of-water alert not active at boot

bool          g_parfumActive     = false;                               // no parfum window active at boot
unsigned long g_parfumEndMs      = 0;                                   // no scheduled expiry time yet
uint16_t      g_parfumSetMin     = 0;                                   // no configured duration yet
ParfumPendingKind g_parfumPendingKind    = PARFUM_PEND_NONE;          // nothing queued at boot
uint8_t           g_parfumPendingMode    = 1;                          // placeholder mode, unused while nothing is queued
DnPayload         g_parfumPendingPayload = {};                        // zero-initialized placeholder payload
bool              g_parfumHavePrevDn     = false;                     // no prior mode/payload snapshot at boot
uint8_t           g_parfumPrevMode       = 1;                         // placeholder mode, unused until g_parfumHavePrevDn is true
DnPayload         g_parfumPrevPayload    = {};                        // zero-initialized placeholder payload

Adafruit_NeoPixel g_strip(STRIP_LED_COUNT, STRIP_PIN, NEO_GRB + NEO_KHZ800); // WS2812 strip driver, configured for this board's pin/count/colour order
StripColor  g_stripCur[STRIP_LED_COUNT] = {};                          // every LED's current colour starts black
StripColor  g_stripTgt[STRIP_LED_COUNT] = {};                          // every LED's target colour starts black
StripMode   g_stripMode  = STRIP_OFF;                                  // strip starts in the off rendering mode
uint8_t     g_animEffect = 0;                                           // animated effect index starts at 0 (unused while mode is OFF/STATIC)
uint8_t     g_animPhase  = 0;                                           // animation phase counter starts at zero
StripColor  g_effectBase1 = { 255, 255, 255 };                        // primary base colour defaults to white
StripColor  g_effectBase2 = { 255, 255, 255 };                        // secondary base colour defaults to white
bool        g_effectDual  = false;                                     // not dual-colour by default
uint8_t     g_stripBrightness = 255;                                    // full brightness by default
uint8_t     g_effectTickMs    = STRIP_EFFECT_TICK_MS;                 // default animated-effect frame period
uint8_t     g_parfumBreatheLevel = 0;                                   // breathe animation starts fully drained
int8_t      g_parfumBreatheDir   = 1;                                   // breathe animation starts in the filling direction
StripColor  g_parfumBreatheColor = {};                                 // breathe colour starts black (set on first use)
const uint8_t PARFUM_BREATHE_ORDER[STRIP_LED_COUNT] = { 4, 5, 3, 6, 2, 7, 1, 8, 0, 9 }; // fill order for the breathe animation, centre-outward

Proto::AckResult g_ackResult = Proto::AckResult::OK;                  // default ACK result until dispatch() sets another
