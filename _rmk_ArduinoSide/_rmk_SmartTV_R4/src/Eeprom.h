#pragma once                                                          // include this header only once per source file
/**
 * File: Eeprom.h
 * Description: Settings table read/write, delta-tracked chunked
 *              persistence, LED/ambient/UDPRAW/motion colour blocks,
 *              cross-boot self-test, and the raw backup dump. Ported 1:1
 *              from _FuZzAPP_SmartTV_R4.ino's EE namespace (~900 lines),
 *              plus the schema-version + CRC16 integrity check called for
 *              by 00_PLAN.md SS4.2/SS4.3 (see Eeprom.cpp's Read() for the
 *              ruling this took given R15 is still open - no
 *              factory-default table exists to fall back to).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include "Scheduler.h"                                                  // SCHED::TaskId for the chunked Write() task
#include "Globals.h"   // EE_SettingDef                                 // settings-table row struct

namespace EE {                                                          // EEPROM persistence subsystem namespace

void WriteTime();                                                       // schedules a deferred, delta-tracked EEPROM write
void Write(SCHED::TaskId taskId);                                       // chunked writer task - writes one dirty byte per tick

void Read();                                                            // loads every persisted setting from EEPROM at boot, validates schema/CRC
void SelfTest();                                                        // cross-boot integrity self-test
void DumpBackup();                                                      // dumps the raw EEPROM contents for backup/diagnostics

uint8_t Get(uint8_t settingId);                                         // reads one setting's current in-RAM value
bool Set(uint8_t settingId, uint8_t value);                            // writes one setting's in-RAM value, flags it dirty
int getChangedCount();                                                  // counts settings currently flagged dirty
const EE_SettingDef* getDef(uint8_t settingId);                        // looks up a setting's metadata row by id
const EE_SettingDef* getDefByIndex(uint8_t index);                     // looks up a setting's metadata row by table index
const char* getName(uint8_t settingId);                                // returns a setting's human-readable name
bool InAnyGroup(const char* name);                                      // true if the given name matches any known settings group
bool IsChanged(uint8_t index);                                          // true if the setting at this table index is flagged dirty
void LogSetting(const EE_SettingDef* def);                             // logs one setting's current value/metadata
void MarkAmbientChanged(uint8_t ledIndex);                             // flags one LED's ambient-background colour dirty
void MarkChanged(uint8_t index);                                        // flags one settings-table index dirty
void MarkColorChanged(uint8_t ledIndex);                                // flags one LED's stored colour/brightness dirty
void MarkMotionChanged();                                               // flags the motion colour block dirty
void MarkUdpChanged();                                                  // flags the UDPRAW colour block dirty
void ClearAllChanges();                                                 // clears every dirty flag without writing

bool w(int index, int value);                                           // low-level raw EEPROM byte write helper

void Debug();                                                           // DIAG_HEALTH CAT_EE - logs this module's full state, see Diag.cpp

} // namespace EE
