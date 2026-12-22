// File: Usage.cpp
// Description: refill tracking and EEPROM persistence. Ported from
//              _FuZzAPP_Diffuser.ino's USAGE namespace, with a schema version byte + a
//              CRC16 added over the persisted block (00_PLAN.md SS4.3 - the original had
//              neither, only a coarse "all-0xFF" virgin-flash sanity check).
// Author: FuzzBC
// Date: 2026-08-27
#include "Usage.h"                                                      // this module's own declarations
#include "Globals.h"                                                    // extern global usage/refill state
#include "Log.h"                                                        // LOG::logMsg()/vlogMsg macro
#include <EEPROM.h>                                                     // persisted usage/refill-history storage
#include "../_rmk_Diffuser_DEF.h"                                       // compile-time constants (EE_ADDR_*, REFILL_HISTORY_SIZE, ...)

namespace USAGE {                                                     // usage history module

/** CRC16-CCITT (poly 0x1021, init 0xFFFF) over the EEPROM usage block,
    offsets [0, EE_ADDR_CRC16) - new vs the original firmware (00_PLAN.md
    SS4.3), closes the "no checksum on any persisted structure" gap. */
/**
 * Accumulates one byte into a running CRC16-CCITT checksum.
 *
 * @param crc Running CRC value before this byte.
 * @param b Byte to accumulate.
 * @returns Updated CRC value after accumulating `b`.
 */
static uint16_t crc16(uint16_t crc, uint8_t b) {                      // accumulates one byte into a running CRC16-CCITT checksum
    crc ^= (uint16_t)b << 8;                                            // fold the new byte into the top of the CRC register
    for (uint8_t i = 0; i < 8; i++)                                    // process one bit per iteration, 8 bits per byte
        crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1); // shift left, XOR the polynomial if the top bit was set
    return crc;                                                          // updated CRC value
}

/**
 * Computes the CRC16 over the persisted EEPROM usage block, excluding the
 * CRC field itself.
 *
 * @returns The computed CRC16 value.
 */
static uint16_t computeEepromCrc() {                                  // computes the CRC16 over the persisted EEPROM usage block, excluding the CRC field itself
    uint16_t crc = 0xFFFF;                                              // CRC16-CCITT standard initial value
    for (int addr = 0; addr < EE_ADDR_CRC16; addr++) crc = crc16(crc, EEPROM.read(addr)); // accumulate every byte before the CRC field's own offset
    return crc;                                                          // final computed CRC
}

/**
 * Computes the average duration across all recorded refill-history entries.
 *
 * @returns Average cycle duration in seconds, or 0 if no history exists yet.
 */
uint32_t averageRefillCycleSec() {                                    // computes the average duration across all recorded refill-history entries
    if (g_refillHistoryCount == 0) return 0;                           // no history yet - nothing to average
    uint64_t sum = 0;                                                    // wide accumulator to avoid overflow across many entries
    for (uint8_t i = 0; i < g_refillHistoryCount; i++) sum += g_refillHistory[i]; // sum every recorded cycle duration
    return (uint32_t)(sum / g_refillHistoryCount);                    // integer average
}

/**
 * Looks up a mode's duty-cycle weighting factor for usage accumulation.
 *
 * @param mode Mode index, 1..MODE_MAX.
 * @returns The mode's duty-cycle factor, or 0.0 if out of range.
 */
float dutyCycleForMode(uint8_t mode) {                                // looks up a mode's duty-cycle weighting factor for usage accumulation
    if (mode < 1 || mode > MODE_MAX) return 0.0f;                     // out of range - no meaningful duty cycle
    return MODE_DUTY_CYCLE[mode - 1];                                 // table lookup, 1-based mode to 0-based index
}

/** A cycle shorter than USAGE_MIN_CYCLE_SEC is NOT pushed into the history -
    almost certainly a still-dry retry attempt rather than a genuine full-
    tank cycle, which would otherwise pollute the rolling average with a
    near-zero outlier. The accumulator resets either way. */
/**
 * Finalizes the current refill cycle: pushes it into the rolling history
 * (unless too short to be a genuine cycle), resets the accumulator, and
 * saves to EEPROM.
 *
 * @returns void.
 */
void finalizeRefillCycle() {                                          // finalizes the current refill cycle
    if (g_usageAccumSec >= USAGE_MIN_CYCLE_SEC) {                     // long enough to count as a genuine refill cycle
        g_refillHistory[g_refillHistoryNext] = g_usageAccumSec;      // record this cycle's duration at the next ring-buffer slot
        g_refillHistoryNext = (g_refillHistoryNext + 1) % REFILL_HISTORY_SIZE; // advance the ring-buffer write position, wrapping around
        if (g_refillHistoryCount < REFILL_HISTORY_SIZE) g_refillHistoryCount++; // grow the recorded count until the buffer is full
        g_totalRefillCount++;                                          // count this cycle toward the lifetime refill total
        LOG::logMsg("USAGE", "refill cycle finalized: %lus (history %u/%u, avg=%lus, total=%lu)", // announce the finalized cycle
                  g_usageAccumSec, g_refillHistoryCount, REFILL_HISTORY_SIZE,
                  averageRefillCycleSec(), g_totalRefillCount);
    } else {                                                             // too short to be a genuine cycle - likely a dry retry attempt
        vlogMsg("USAGE", "cycle too short (%lus < %lus) - not counted as a refill", // verbose-log the discarded short cycle
                  g_usageAccumSec, (unsigned long)USAGE_MIN_CYCLE_SEC);
    }
    g_usageAccumSec = 0;                                                // reset the whole-seconds accumulator for the next cycle
    g_usageFracSec  = 0.0f;                                             // reset the sub-second remainder for the next cycle
    saveUsageToEeprom(true);                                            // persist the updated state, including history, immediately
}

/** Remove exactly one entry from the refill-history ring buffer and shift
    everything after it down by one. The only history-editing command on
    purpose - deliberately no bulk "clear everything" (too easy to fire by
    mistake and wipe the whole average in one click).
    @param oneBasedIndex 1..g_refillHistoryCount, oldest-first (matches the
           history-query reply's numbering, entry 1 = oldest). */
/**
 * Removes exactly one entry from the refill-history ring buffer, shifting
 * all later entries down by one.
 *
 * @param oneBasedIndex 1-based index into the history, oldest-first (matches the history-query reply's numbering).
 * @returns True if the entry was removed; false if `oneBasedIndex` was out of range.
 */
bool removeHistoryEntryAt(uint8_t oneBasedIndex) {                    // removes exactly one entry from the refill-history ring buffer, shifting all later entries down by one
    if (oneBasedIndex < 1 || oneBasedIndex > g_refillHistoryCount) return false; // reject an out-of-range index

    uint32_t ordered[REFILL_HISTORY_SIZE] = {0};                       // scratch array holding the history in oldest-first logical order
    for (uint8_t i = 0; i < g_refillHistoryCount; i++) {              // walk every recorded entry in logical (oldest-first) order
        uint8_t srcIdx = (g_refillHistoryCount < REFILL_HISTORY_SIZE) // buffer not yet full - logical order matches physical order
                       ? i
                       : (uint8_t)((g_refillHistoryNext + i) % REFILL_HISTORY_SIZE); // buffer full - oldest entry is right after the write cursor
        ordered[i] = g_refillHistory[srcIdx];                          // copy this entry into logical order
    }

    uint8_t removeAt = oneBasedIndex - 1;                              // convert the 1-based caller index to a 0-based array index
    LOG::logMsg("USAGE", "refill history entry %u/%u removed (%lus) - rest shift down (lifetime count [%lu] and live cycle unaffected)", // announce the removal
              oneBasedIndex, g_refillHistoryCount, ordered[removeAt], g_totalRefillCount);
    for (uint8_t i = removeAt; i < g_refillHistoryCount - 1; i++) ordered[i] = ordered[i + 1]; // shift every later entry down by one slot

    g_refillHistoryCount--;                                             // one fewer entry now recorded
    for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) g_refillHistory[i] = (i < g_refillHistoryCount) ? ordered[i] : 0; // rewrite the ring buffer in physical order, zeroing the tail
    g_refillHistoryNext = g_refillHistoryCount % REFILL_HISTORY_SIZE; // reset the write cursor to right after the last valid entry
    saveUsageToEeprom(true);                                            // persist the updated history immediately
    return true;                                                         // the entry was removed
}

/**
 * Loads and validates persisted usage state from EEPROM via a schema
 * version check and CRC16 verification, starting from a clean, zeroed
 * state if either check fails.
 *
 * @returns void.
 */
void loadUsageFromEeprom() {                                          // loads and validates persisted usage state from EEPROM via a schema version check and CRC16 verification, starting from a clean, zeroed state if
#ifdef DIF_TEST_MODE                                                  // test build only
    g_usageAccumSec          = 0;                                       // test builds start with a clean accumulator, ignoring EEPROM entirely
    g_refillHistoryCount     = 0;                                       // no history to start
    g_refillHistoryNext      = 0;                                       // ring-buffer write cursor at the start
    g_totalRefillCount       = 0;                                       // lifetime refill count reset
    for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) g_refillHistory[i] = 0; // zero every history slot
    g_usageLastSavedAccumSec = 0;                                       // nothing saved yet, in this clean state
    LOG::logMsg("USAGE", "test mode - EEPROM skipped, starting from zero"); // announce the test-mode skip
    return;                                                               // test builds never touch EEPROM for usage state
#endif                                                                // end of the test-build part
    uint8_t schemaVer = EEPROM.read(EE_ADDR_SCHEMA_VER);               // persisted schema version byte
    uint16_t storedCrc; EEPROM.get(EE_ADDR_CRC16, storedCrc);         // persisted CRC16 value
    bool crcOk = (computeEepromCrc() == storedCrc);                   // whether the live block's CRC matches what was stored

    if (schemaVer != EE_SCHEMA_VERSION || !crcOk) {                   // unknown schema version, or the block failed its CRC check
        // Virgin flash (0xFF), a corrupted block, or a schema this build
        // doesn't know how to migrate - start clean rather than trust
        // garbage. A real migration path belongs here once EE_SCHEMA_VERSION
        // is ever bumped past 1; there's nothing to migrate FROM yet.
        LOG::logMsg("USAGE", "EEPROM %s (schema=%u expected=%u, crc %s) - starting from zero", // announce the reason for starting clean
                  (schemaVer == 0xFF) ? "virgin" : "unreadable",
                  schemaVer, (unsigned)EE_SCHEMA_VERSION, crcOk ? "ok" : "MISMATCH");
        g_usageAccumSec = 0;                                            // zero the accumulator
        g_refillHistoryCount = 0;                                       // zero the history count
        g_refillHistoryNext = 0;                                        // zero the ring-buffer write cursor
        g_totalRefillCount = 0;                                         // zero the lifetime refill count
        for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) g_refillHistory[i] = 0; // zero every history slot
        g_usageLastSavedAccumSec = 0;                                   // nothing saved yet, in this clean state
        saveUsageToEeprom(true);   // persist a known-good block + fresh CRC immediately
        return;                                                          // nothing more to load - state is now the clean default
    }

    EEPROM.get(EE_ADDR_USAGE_ACCUM,    g_usageAccumSec);              // load the persisted usage accumulator
    EEPROM.get(EE_ADDR_REFILL_COUNT,   g_refillHistoryCount);         // load the persisted history entry count
    EEPROM.get(EE_ADDR_REFILL_NEXT,    g_refillHistoryNext);          // load the persisted ring-buffer write cursor
    EEPROM.get(EE_ADDR_TOTAL_REFILLS,  g_totalRefillCount);           // load the persisted lifetime refill count
    for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) {               // every history slot
        EEPROM.get(EE_ADDR_REFILL_HISTORY + i * 4, g_refillHistory[i]); // load this slot's persisted duration
    }

    if (g_refillHistoryCount > REFILL_HISTORY_SIZE) g_refillHistoryCount = 0; // defensive clamp against an implausible loaded count
    if (g_refillHistoryNext  >= REFILL_HISTORY_SIZE) g_refillHistoryNext = 0; // defensive clamp against an implausible loaded cursor
    if (g_refillHistoryCount == 0) {                                    // no valid history loaded
        g_refillHistoryNext = 0;                                        // reset the write cursor to match
        for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) g_refillHistory[i] = 0; // zero every history slot, for a consistent empty state
    }

    g_usageLastSavedAccumSec = g_usageAccumSec;                       // the just-loaded value counts as "already saved"

    LOG::logMsg("USAGE", "loaded: accum=%lus history=%u/%u total=%lu avg=%lus", // announce the successfully loaded state
              g_usageAccumSec, g_refillHistoryCount, REFILL_HISTORY_SIZE,
              g_totalRefillCount, averageRefillCycleSec());
}

/** @param includeHistory false = only the live accumulator (periodic
    checkpoint); true = everything, used right after a refill cycle
    finalizes. The schema version + CRC16 are (re)written every save. */
/**
 * Writes usage state, the schema version, and a fresh CRC16 to EEPROM.
 *
 * @param includeHistory False to write only the live accumulator (periodic checkpoint); true to write everything (after a refill cycle finalizes).
 * @returns void.
 */
void saveUsageToEeprom(bool includeHistory) {                         // writes usage state, the schema version, and a fresh CRC16 to EEPROM
    g_usageLastSaveMs        = millis();                               // record when this save happened
    g_usageLastSavedAccumSec = g_usageAccumSec;                       // record what value was saved, for future dirty-checks
#ifdef DIF_TEST_MODE                                                  // test build only
    (void)includeHistory;                                               // suppress an unused-parameter warning in test builds
    return;                                                              // test builds never actually touch EEPROM
#endif                                                                // end of the test-build part
    EEPROM.write(EE_ADDR_SCHEMA_VER, EE_SCHEMA_VERSION);              // write the current schema version byte
    EEPROM.put(EE_ADDR_USAGE_ACCUM, g_usageAccumSec);                 // write the usage accumulator
    if (includeHistory) {                                               // a full save was requested, including refill history
        EEPROM.put(EE_ADDR_REFILL_COUNT,  g_refillHistoryCount);     // write the history entry count
        EEPROM.put(EE_ADDR_REFILL_NEXT,   g_refillHistoryNext);      // write the ring-buffer write cursor
        EEPROM.put(EE_ADDR_TOTAL_REFILLS, g_totalRefillCount);       // write the lifetime refill count
        for (uint8_t i = 0; i < REFILL_HISTORY_SIZE; i++) {           // every history slot
            EEPROM.put(EE_ADDR_REFILL_HISTORY + i * 4, g_refillHistory[i]); // write this slot's duration
        }
    }
    uint16_t crc = computeEepromCrc();                                 // recompute the CRC over everything just written
    EEPROM.put(EE_ADDR_CRC16, crc);                                    // write the fresh CRC
    EEPROM.commit();                                                     // flush the EEPROM emulation buffer to flash
}

/** Sub-second remainder (e.g. M2's 0.5x duty) is carried in g_usageFracSec
    across calls rather than rounded off each time - rounding per-tick would
    silently inflate M2's weighted total back up to full duty. */
/**
 * Accumulates mode-weighted usage time since the last call, and triggers a
 * periodic EEPROM checkpoint save when the accumulator has actually changed.
 *
 * @returns void.
 */
void tickUsageAccum() {                                               // accumulates mode-weighted usage time since the last call, and triggers a periodic EEPROM checkpoint save when the accumulator has actually changed
    unsigned long now     = millis();                                   // current time
    unsigned long elapsed = now - g_usageLastTickMs;                  // time elapsed since the last tick
    g_usageLastTickMs     = now;                                        // record this tick's time for the next call

    if (g_powered && !g_outOfWater) {                                  // only accumulate usage while actually powered and not out of water
        g_usageFracSec += (elapsed / 1000.0f) * dutyCycleForMode(g_mode); // add this tick's mode-weighted elapsed time to the sub-second remainder
        uint32_t wholeSec = (uint32_t)g_usageFracSec;                 // whole seconds now available to promote
        if (wholeSec > 0) {                                              // at least one whole second has accumulated
            g_usageAccumSec += wholeSec;                               // promote it into the whole-seconds accumulator
            g_usageFracSec  -= wholeSec;                               // keep only the sub-second remainder
        }
    }

    if (now - g_usageLastCheckMs >= USAGE_EEPROM_CHECKPOINT_MS) {    // enough time has passed for a periodic checkpoint check
        g_usageLastCheckMs = now;                                       // record this checkpoint check's time
        if (g_usageAccumSec != g_usageLastSavedAccumSec) {            // the accumulator has actually changed since the last save
            saveUsageToEeprom(false);                                  // save just the accumulator (not the full history)
        } else {                                                         // nothing changed since the last save
            vlogMsg("USAGE", "checkpoint skipped - accum unchanged (%lus) since last save", g_usageAccumSec); // verbose-log the skipped checkpoint
        }
    }
}

} // namespace USAGE
