#pragma once // include this header at most once per translation unit
// File: Usage.h
// Description: refill tracking and EEPROM persistence. Ported from
//              _FuZzAPP_Diffuser.ino's USAGE namespace, with a schema version byte + a
//              CRC16 added over the persisted block (00_PLAN.md SS4.3 - the original had
//              neither, only a coarse "all-0xFF" virgin-flash sanity check).
// Author: FuzzBC
// Date: 2026-08-27
#include <Arduino.h>                                                    // core Arduino types

namespace USAGE {                                                     // usage history module

uint32_t averageRefillCycleSec();                                       // average duration across refill history entries
float dutyCycleForMode(uint8_t mode);                                   // look up mode's duty-cycle weighting factor
void finalizeRefillCycle();                                             // push completed cycle into history, reset accumulator, save
void loadUsageFromEeprom();                                             // load/validate persisted usage state via schema+CRC check
void saveUsageToEeprom(bool includeHistory);                           // write usage state, schema version, CRC to EEPROM
void tickUsageAccum();                                                   // accumulate mode-weighted usage time, periodic EEPROM checkpoint
bool removeHistoryEntryAt(uint8_t oneBasedIndex);                       // delete one refill-history entry, shift rest

} // namespace USAGE
