#pragma once                                                          // include this header only once per source file
#include <Arduino.h>                                                    // core Arduino types
/**
 * File: DebugConfig.h
 * Description: RUNTIME debug/verbose switches, one pair per module, ALL
 *              OFF by default. Flip a module's normal tier on for
 *              state-transition/decision/result detail, or its verbose
 *              tier for per-tick/per-frame/per-byte detail, via
 *              SET_DEBUG_FLAGS (see AppLink.cpp) - from the phone app's
 *              debug grid or the TestMode HTA tool, no recompile needed.
 *              Not persisted: resets to all-off on every reboot, same as
 *              SET_TELNET_ENABLE/SET_TELNET_VERBOSITY, so a flag left on
 *              during a debugging session can't linger unnoticed after a
 *              power cycle.
 *
 *              This was compile-time-only (#if DBG_X, code not even
 *              linked in when off) before this - genuinely zero-cost when
 *              off, but needed a recompile+reflash to change. Runtime
 *              control needed the tradeoff the other way: every
 *              DLOG_x()/DLOGV_x() call site's code and string literals
 *              are now always compiled in (permanent, small flash cost),
 *              and the check moves to a cheap `if` at each call site
 *              instead of vanishing entirely - board has headroom for
 *              this (see build size). Routed through the same
 *              termMsgLog() channel as everything else (Serial mirror,
 *              Telnet mirror - gated further by SET_TELNET_VERBOSITY>=1 -
 *              and the UDP/MQTT LOG frame).
 *
 *              Usage in a module's .cpp (already includes AppLink.h for
 *              APP::termMsgLog and Globals.h for this header, both pulled
 *              in by nearly every module):
 *                DLOG_TV("pin read [%d] debounced", pin);           // normal tier
 *                DLOGV_TV("raw pin sample [%d] at [%lu] ms", pin, millis()); // verbose tier
 * Author: FuzzBC
 * Date: 2026-08-27
 */

namespace DBG {                                                         // runtime debug-flag subsystem namespace

// Order here is the wire protocol's module index (SET_DEBUG_FLAGS'
// `module` field / TELEM_DEBUG_FLAGS' bit position) - the app and
// TestMode HTA both hard-code this same order, so it must not be
// reordered without updating them too (SettingsManager.SET_Debug-style
// list on the app side, data.js's module list on the HTA side).
enum Module {                                                            // wire-protocol module index, order is contractual (see comment above)
    MOD_NET = 0, MOD_LED, MOD_TV, MOD_MOTION, MOD_HB, MOD_EE, MOD_UDPRAW, // modules 0-6
    MOD_BME, MOD_LISENS, MOD_APP, MOD_DIF, MOD_MQTT, MOD_MQTTCRED,       // modules 7-12
    MOD_TELNET, MOD_TASK,                                                // modules 13-14
    MOD_COUNT                                                            // sentinel - total number of modules
};

extern uint16_t NormalMask;    // bit i = Module i's normal tier is live
extern uint16_t VerboseMask;   // bit i = Module i's verbose tier is live
extern uint32_t EnabledSinceMs; // millis() timestamp of the transition from "all off" to "something on" - meaningless while AnyOn() is false

/**
 * Checks whether a module's normal (non-verbose) debug tier is enabled.
 *
 * @param m The module to check.
 * @returns true if bit m of NormalMask is set, false otherwise.
 */
inline bool Normal(Module m)  { return (NormalMask  >> m) & 1; }       // test bit m of the normal-tier mask

/**
 * Checks whether a module's verbose debug tier is enabled.
 *
 * @param m The module to check.
 * @returns true if bit m of VerboseMask is set, false otherwise.
 */
inline bool Verbose(Module m) { return (VerboseMask >> m) & 1; }       // test bit m of the verbose-tier mask

/**
 * Checks whether any module has any debug tier currently enabled.
 *
 * @returns true if NormalMask or VerboseMask has any bit set, false if every module is fully off.
 */
inline bool AnyOn()           { return NormalMask || VerboseMask; }    // true if either mask has any bit set

/** Sets one module's flags. Out-of-range module ids are ignored. Stamps
    EnabledSinceMs on the all-off -> something-on transition, for
    AppLink.cpp's T_DebugFlagsWatchdog (10-minute hard ceiling, see
    DEBUG_FLAGS_MAX_ON_MS). Does NOT itself send TELEM_DEBUG_FLAGS - see
    AppLink.cpp's SET_DEBUG_FLAGS handler, which calls this then pushes the
    fresh mask back so the UI stays in sync.
    @param m The module whose flags to set.
    @param normal New state for the module's normal debug tier.
    @param verbose New state for the module's verbose debug tier.
    @returns void — updates NormalMask/VerboseMask (and EnabledSinceMs on the off->on edge) as a side effect. */
void Set(Module m, bool normal, bool verbose);                        // switches the two debug levels of one module

/** Clears every module's flags at once - used by T_DebugFlagsWatchdog when
    the 10-minute ceiling is hit or no channel (app/Telnet/Serial) is
    actually connected to see the output anymore. Same "does not send
    TELEM_DEBUG_FLAGS" contract as Set().
    @returns void — zeroes NormalMask and VerboseMask as a side effect. */
void ClearAll();                                                      // switches every debug flag off

} // namespace DBG

// ---- Macro pairs: real call gated by a runtime check, one per module ----
#define DLOG_NET(...)        do { if (DBG::Normal(DBG::MOD_NET))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_NET, "NET", __func__, __VA_ARGS__); } while (0)   // NET normal-tier log
#define DLOGV_NET(...)       do { if (DBG::Verbose(DBG::MOD_NET))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_NET, "NET", __func__, __VA_ARGS__); } while (0)   // NET verbose-tier log

#define DLOG_LED(...)        do { if (DBG::Normal(DBG::MOD_LED))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_LED, "LED", __func__, __VA_ARGS__); } while (0)   // LED normal-tier log
#define DLOGV_LED(...)       do { if (DBG::Verbose(DBG::MOD_LED))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_LED, "LED", __func__, __VA_ARGS__); } while (0)   // LED verbose-tier log

#define DLOG_TV(...)         do { if (DBG::Normal(DBG::MOD_TV))        APP::termMsgLog(APP_LOG_DBG, APP_SRC_TV, "TV", __func__, __VA_ARGS__); } while (0)     // TV normal-tier log
#define DLOGV_TV(...)        do { if (DBG::Verbose(DBG::MOD_TV))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_TV, "TV", __func__, __VA_ARGS__); } while (0)     // TV verbose-tier log

#define DLOG_MOTION(...)     do { if (DBG::Normal(DBG::MOD_MOTION))    APP::termMsgLog(APP_LOG_DBG, APP_SRC_MOTION, "MOTION", __func__, __VA_ARGS__); } while (0) // MOTION normal-tier log
#define DLOGV_MOTION(...)    do { if (DBG::Verbose(DBG::MOD_MOTION))   APP::termMsgLog(APP_LOG_DBG, APP_SRC_MOTION, "MOTION", __func__, __VA_ARGS__); } while (0) // MOTION verbose-tier log

#define DLOG_HB(...)         do { if (DBG::Normal(DBG::MOD_HB))        APP::termMsgLog(APP_LOG_DBG, APP_SRC_HB, "HB", __func__, __VA_ARGS__); } while (0)     // HB normal-tier log
#define DLOGV_HB(...)        do { if (DBG::Verbose(DBG::MOD_HB))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_HB, "HB", __func__, __VA_ARGS__); } while (0)     // HB verbose-tier log

#define DLOG_EE(...)         do { if (DBG::Normal(DBG::MOD_EE))        APP::termMsgLog(APP_LOG_DBG, APP_SRC_EE, "EE", __func__, __VA_ARGS__); } while (0)     // EE normal-tier log
#define DLOGV_EE(...)        do { if (DBG::Verbose(DBG::MOD_EE))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_EE, "EE", __func__, __VA_ARGS__); } while (0)     // EE verbose-tier log

#define DLOG_UDPRAW(...)     do { if (DBG::Normal(DBG::MOD_UDPRAW))    APP::termMsgLog(APP_LOG_DBG, APP_SRC_UDPRAW, "UDPRAW", __func__, __VA_ARGS__); } while (0) // UDPRAW normal-tier log
#define DLOGV_UDPRAW(...)    do { if (DBG::Verbose(DBG::MOD_UDPRAW))   APP::termMsgLog(APP_LOG_DBG, APP_SRC_UDPRAW, "UDPRAW", __func__, __VA_ARGS__); } while (0) // UDPRAW verbose-tier log

#define DLOG_BME(...)        do { if (DBG::Normal(DBG::MOD_BME))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_BME, "BME", __func__, __VA_ARGS__); } while (0)   // BME normal-tier log
#define DLOGV_BME(...)       do { if (DBG::Verbose(DBG::MOD_BME))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_BME, "BME", __func__, __VA_ARGS__); } while (0)   // BME verbose-tier log

#define DLOG_LISENS(...)     do { if (DBG::Normal(DBG::MOD_LISENS))    APP::termMsgLog(APP_LOG_DBG, APP_SRC_LUX, "LISENS", __func__, __VA_ARGS__); } while (0) // LISENS normal-tier log
#define DLOGV_LISENS(...)    do { if (DBG::Verbose(DBG::MOD_LISENS))   APP::termMsgLog(APP_LOG_DBG, APP_SRC_LUX, "LISENS", __func__, __VA_ARGS__); } while (0) // LISENS verbose-tier log

#define DLOG_APP(...)        do { if (DBG::Normal(DBG::MOD_APP))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_APP, "APP", __func__, __VA_ARGS__); } while (0)   // APP normal-tier log
#define DLOGV_APP(...)       do { if (DBG::Verbose(DBG::MOD_APP))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_APP, "APP", __func__, __VA_ARGS__); } while (0)   // APP verbose-tier log

#define DLOG_DIF(...)        do { if (DBG::Normal(DBG::MOD_DIF))       APP::termMsgLog(APP_LOG_DBG, APP_SRC_DIF, "DIF", __func__, __VA_ARGS__); } while (0)   // DIF normal-tier log
#define DLOGV_DIF(...)       do { if (DBG::Verbose(DBG::MOD_DIF))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_DIF, "DIF", __func__, __VA_ARGS__); } while (0)   // DIF verbose-tier log

#define DLOG_MQTT(...)       do { if (DBG::Normal(DBG::MOD_MQTT))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_SYS, "MQTT", __func__, __VA_ARGS__); } while (0)  // MQTT normal-tier log
#define DLOGV_MQTT(...)      do { if (DBG::Verbose(DBG::MOD_MQTT))     APP::termMsgLog(APP_LOG_DBG, APP_SRC_SYS, "MQTT", __func__, __VA_ARGS__); } while (0)  // MQTT verbose-tier log

#define DLOG_MQTTCRED(...)   do { if (DBG::Normal(DBG::MOD_MQTTCRED))  APP::termMsgLog(APP_LOG_DBG, APP_SRC_SYS, "MQTTCRED", __func__, __VA_ARGS__); } while (0) // MQTTCRED normal-tier log
#define DLOGV_MQTTCRED(...)  do { if (DBG::Verbose(DBG::MOD_MQTTCRED)) APP::termMsgLog(APP_LOG_DBG, APP_SRC_SYS, "MQTTCRED", __func__, __VA_ARGS__); } while (0) // MQTTCRED verbose-tier log

#define DLOG_TELNET(...)     do { if (DBG::Normal(DBG::MOD_TELNET))    APP::termMsgLog(APP_LOG_DBG, APP_SRC_SYS, "TELNET", __func__, __VA_ARGS__); } while (0) // TELNET normal-tier log
#define DLOGV_TELNET(...)    do { if (DBG::Verbose(DBG::MOD_TELNET))   APP::termMsgLog(APP_LOG_DBG, APP_SRC_SYS, "TELNET", __func__, __VA_ARGS__); } while (0) // TELNET verbose-tier log

#define DLOG_TASK(...)       do { if (DBG::Normal(DBG::MOD_TASK))      APP::termMsgLog(APP_LOG_DBG, APP_SRC_TASK, "TASK", __func__, __VA_ARGS__); } while (0) // TASK normal-tier log
#define DLOGV_TASK(...)      do { if (DBG::Verbose(DBG::MOD_TASK))     APP::termMsgLog(APP_LOG_DBG, APP_SRC_TASK, "TASK", __func__, __VA_ARGS__); } while (0) // TASK verbose-tier log
