/**
 * File:        DebugConfig.cpp
 * Description: Runtime debug/verbose logging tier state. Owns the two
 *              per-module bitmasks (NormalMask/VerboseMask) that back
 *              DebugConfig.h's inline Normal()/Verbose()/AnyOn() checks,
 *              plus the timestamp of when any tier was last turned on.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "DebugConfig.h"                                             // this file's own declarations

namespace DBG {                                                      // runtime debug/verbose flags namespace

uint16_t NormalMask  = 0;                                            // bit i set = module i's normal-tier logging is on
uint16_t VerboseMask = 0;                                            // bit i set = module i's verbose-tier logging is on
uint32_t EnabledSinceMs = 0;                                         // millis() timestamp of when any tier last turned on

/**
 * Sets one module's normal/verbose debug flag bits, stamping
 * EnabledSinceMs the moment logging transitions from fully-off to
 * any-tier-on.
 *
 * @param m       Module id to update.
 * @param normal  New normal-tier state for this module.
 * @param verbose New verbose-tier state for this module.
 * @returns void — updates NormalMask/VerboseMask/EnabledSinceMs as a side effect.
 */
void Set(Module m, bool normal, bool verbose) {                     // sets one module's debug flag bits, stamps enable time
    if (m < 0 || m >= MOD_COUNT) return;                              // out-of-range module id, ignore
    bool wasOn = AnyOn();                                             // whether any tier was on before this change
    uint16_t mask = (uint16_t)1 << m;                                 // this module's single bit
    if (normal)  NormalMask  |= mask; else NormalMask  &= ~mask;      // set or clear the normal-tier bit
    if (verbose) VerboseMask |= mask; else VerboseMask &= ~mask;      // set or clear the verbose-tier bit
    if (!wasOn && AnyOn()) EnabledSinceMs = millis();                 // stamp the transition from fully-off to any-tier-on
}

/**
 * Clears every module's normal/verbose debug flags.
 *
 * @returns void — resets NormalMask/VerboseMask to zero as a side effect.
 */
void ClearAll() {                                                    // clears every module's normal/verbose debug flags
    NormalMask = 0;                                                   // clear all normal-tier bits
    VerboseMask = 0;                                                  // clear all verbose-tier bits
}

} // namespace DBG
