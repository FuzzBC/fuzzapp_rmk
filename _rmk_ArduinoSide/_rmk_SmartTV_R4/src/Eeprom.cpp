/**
 * File:        Eeprom.cpp
 * Description: EEPROM persistence layer. Owns the settings metadata
 *              table (EE_SETTINGS_TABLE), the in-RAM setting mirror
 *              (EE_SET[]) with change-tracking bitmasks, the chunked
 *              delta-write scheduler (WriteTime()/Write(), 1 byte per
 *              tick so a save never blocks the loop), the schema-
 *              version + CRC16 integrity gate on Read(), the cross-boot
 *              persistence self-test, and the raw backup dump.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Eeprom.h"                                                  // this file's own declarations
#include "Globals.h"                                                 // EE::State, EE_SET, EE_Changed, LED::State, MOTION::State
#include "Led.h"                                                     // CRGB type
#include "AppLink.h"                                                 // APP::termMsgLog, APP::Notify_Saved
#include "Debug.h"                                                   // DLOG_EE/DLOGV_EE macros
#include <EEPROM.h>                                                  // EEPROM.read/update/get/put/length
#include <string.h>                                                  // memset, strncmp, strlen

namespace EE {                                                       // EEPROM persistence namespace

// True if any w() call during the current chunked write cycle failed its
// readback verification. Reset at the start of each cycle in WriteTime(),
// checked at completion in Write() so a real EEPROM failure is reported to
// the app via Notify_Saved() instead of always claiming success.
static bool g_writeHadError = false;                                 // true if any byte in the current write cycle failed readback

static const char* const EE_GROUPS[] PROGMEM = { "TV_", "MOTION_", "UDPRAW_", "HB_", "OTHER_", "TASK_", "DIF_" }; // known setting-name group prefixes
static const uint8_t EE_GROUP_COUNT = sizeof(EE_GROUPS) / sizeof(EE_GROUPS[0]); // number of entries in EE_GROUPS

/**
 * CRC16-CCITT (poly 0x1021, init 0xFFFF) over the whole persisted region
 * [EE_ADDR_SET, EE_ADDR_MAX) - new vs the original firmware (00_PLAN.md
 * SS4.3), closes the "no checksum on any persisted structure" gap. Same
 * algorithm as the Diffuser's Usage.cpp port.
 *
 * @param crc Running CRC value.
 * @param b   Next byte to fold in.
 * @returns The updated CRC value.
 */
static uint16_t crc16(uint16_t crc, uint8_t b) {                    // CRC16-CCITT accumulator step
    crc ^= (uint16_t)b << 8;                                         // fold the byte into the high half of the CRC
    for (uint8_t i = 0; i < 8; i++)                                  // process all 8 bits of this byte
        crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1); // shift, XOR the polynomial if the top bit was set
    return crc;                                                       // return the updated CRC
}

/**
 * Computes the CRC16 over the whole persisted EEPROM region.
 *
 * @returns The computed CRC16 value.
 */
static uint16_t computeEepromCrc() {                                // computes CRC16 over the persisted EEPROM region
    uint16_t crc = 0xFFFF;                                            // CRC16-CCITT initial value
    for (int addr = EE_ADDR_SET; addr < EE_ADDR_MAX; addr++) crc = crc16(crc, EEPROM.read(addr)); // fold in every byte of the region
    return crc;                                                       // the final CRC
}

/**
 * Persist the schema version + a fresh CRC16 over the just-written region.
 * Called once at the end of every completed Write() cycle.
 *
 * @returns void — persists the schema version and CRC16 as a side effect.
 */
static void writeSchemaAndCrc() {                                   // persists schema version and a fresh CRC16
    EEPROM.update(EE_ADDR_SCHEMA_VER, EE_SCHEMA_VERSION);            // write the current schema version
    uint16_t crc = computeEepromCrc();                                // compute the fresh CRC over the just-written region
    EEPROM.put(EE_ADDR_CRC16, crc);                                   // persist the CRC
}

/**
 * Schedule (or re-schedule) the chunked EEPROM write after EE_SAVE_TIME ms.
 * Resets EE::State.Index to EE_START_READ_INDEX, kills any existing Write
 * task, and registers a new one. Call after any change to EE_SET[], LED
 * colours, or motion colour that should be persisted across power cycles.
 *
 * @returns void — schedules the chunked write task if changes are pending as a side effect.
 */
void WriteTime() {                                                   // schedules a chunked EEPROM write if changes are pending
    bool hasChanges = false;                                          // true if anything at all needs writing

    for (unsigned int i = 0; i < sizeof(EE_Changed); i++) {           // scan the settings dirty bitmask
        if (EE_Changed[i] != 0) {                                     // at least one setting is dirty
            hasChanges = true;                                        // mark as having changes
            break;                                                    // no need to scan further
        }
    }

    if (!hasChanges) {                                                 // no dirty settings found yet
        for (int i = 0; i < LED_NUM; i++) {                            // scan every LED's color/ambient dirty bits
            if (BIT_TEST(EE_ColorChanged, i) || BIT_TEST(EE_AmbientChanged, i)) { // this LED's color or ambient color is dirty
                hasChanges = true;                                     // mark as having changes
                break;                                                 // no need to scan further
            }
        }
    }

    if (!hasChanges) {                                                 // still nothing found
        hasChanges = EE_UdpChanged || EE_MotionChanged;                // check the ambilight/motion dirty flags
    }

    if (!hasChanges) {                                                 // truly nothing to write
        return;                                                        // nothing to schedule
    }

    if (EE::State.tID != SCHED::TASK_ID_NONE) {                       // a write task is already scheduled
        SCHED::KillId(EE::State.tID);                                  // cancel it - we're about to reschedule from scratch
    }

    EE::State.Index = EE_START_READ_INDEX;                            // reset the chunked-write cursor to the start
    g_writeHadError = false;                                           // reset the error flag for this fresh cycle

    DLOG_EE("changes pending - scheduling chunked write in [%d] ms", EE_SAVE_TIME); // log the scheduling
    EE::State.tID = SCHED::AddTask("Write", "Write", Write, SCHED::Unit::MS, EE_SAVE_DELAY_BETWEEN_CHUNKS, EE_SAVE_TIME, true); // register the chunked write task
}

/**
 * Chunked EEPROM write task - delta mode: writes only changed data per
 * invocation (settings/LED colours/ambient/UDPRAW/motion), 1 byte per
 * call, EE_SAVE_DELAY_BETWEEN_CHUNKS ms apart. Self-terminates when done,
 * persisting the schema version + CRC16 over the region. Do not call
 * directly - scheduled by WriteTime().
 *
 * @param taskId This task's own scheduler id (unused directly, but used via EE::State.tID).
 * @returns void — writes the next dirty byte (if any) as a side effect.
 */
void Write(SCHED::TaskId taskId) {                                  // chunked delta write task, writes 1 byte per call
    (void)taskId;                                                      // unused parameter, silence the warning

    if (EE::State.Index == EE_START_READ_INDEX) {                     // first tick of a fresh cycle - re-verify there's still work to do
        bool hasChanges = false;                                       // true if anything at all still needs writing

        for (unsigned int i = 0; i < sizeof(EE_Changed); i++) {        // scan the settings dirty bitmask
            if (EE_Changed[i] != 0) {                                  // at least one setting is dirty
                hasChanges = true;                                     // mark as having changes
                break;                                                 // no need to scan further
            }
        }

        if (!hasChanges) {                                              // no dirty settings found yet
            for (int i = 0; i < LED_NUM; i++) {                         // scan every LED's color/ambient dirty bits
                if (BIT_TEST(EE_ColorChanged, i) || BIT_TEST(EE_AmbientChanged, i)) { // this LED's color or ambient color is dirty
                    hasChanges = true;                                  // mark as having changes
                    break;                                              // no need to scan further
                }
            }
        }

        if (!hasChanges) {                                              // still nothing found
            hasChanges = EE_UdpChanged || EE_MotionChanged;             // check the ambilight/motion dirty flags
        }

        if (!hasChanges) {                                              // truly nothing to write (shouldn't normally happen)
            SCHED::KillId(EE::State.tID);                               // stop this task
            EE::State.tID = SCHED::TASK_ID_NONE;   // else "save pending" reads true forever - KillId() deactivates the slot, doesn't clear our own copy of its id
            return;                                                     // done
        }
    }

    const int idx = EE::State.Index;                                  // the address this tick will consider

    const int ADDR_SET      = EE_START_READ_INDEX;                    // start of the settings region
    const int ADDR_COLOR    = ADDR_SET   + EE_MEM_X;                  // start of the LED colour region
    const int ADDR_AMBIENT  = ADDR_COLOR + (LED_NUM << 2);            // start of the ambient colour region
    const int ADDR_UDP      = ADDR_AMBIENT + (LED_NUM << 2);          // start of the ambilight (UDPRAW) region
    const int ADDR_MOTION   = ADDR_UDP   + 4;                          // start of the motion colour region
    const int ADDR_MAX      = ADDR_MOTION + 3;                         // end of the persisted region

    // 1. Settings - delta: write only changed
    if (idx < ADDR_COLOR) {                                            // still within the settings region
        int offset = idx - ADDR_SET;                                   // this setting's index

        if (!IsChanged(offset)) {                                      // this setting isn't dirty
            EE::State.Index++;                                          // skip to the next address
            return;                                                     // done for this tick
        }

        if (!w(idx, EE_SET[offset])) g_writeHadError = true;           // write the dirty setting, flag on failure

        EE::State.Index++;                                              // advance to the next address
        return;                                                         // done for this tick
    }

    // 2. LED colour data - delta: write only changed LEDs
    if (idx < ADDR_AMBIENT) {                                          // still within the LED colour region
        int offset    = idx - ADDR_COLOR;                              // byte offset within the colour block
        int n         = offset >> 2;                                   // which LED (4 bytes per LED)
        int component = offset % 4;                                    // which byte within that LED's 4-byte record

        if (!BIT_TEST(EE_ColorChanged, n)) {                           // this LED's colour isn't dirty
            EE::State.Index += 4 - component;                          // skip the rest of this LED's record
            return;                                                     // done for this tick
        }

        uint8_t value;                                                  // the byte to write
        if (component == 0) {                                          // red channel
            value = LED::State.StoredColor[n].r;                       // read the stored red channel
        } else if (component == 1) {                                   // green channel
            value = LED::State.StoredColor[n].g;                       // read the stored green channel
        } else if (component == 2) {                                   // blue channel
            value = LED::State.StoredColor[n].b;                       // read the stored blue channel
        } else {                                                        // brightness byte
            value = LED::State.StoredBrightness[n];                    // read the stored brightness
        }
        if (!w(idx, value)) g_writeHadError = true;                    // write the byte, flag on failure

        EE::State.Index++;                                              // advance to the next address
        return;                                                         // done for this tick
    }

    // 3. Ambient data - delta: write only changed ambient
    if (idx < ADDR_UDP) {                                               // still within the ambient colour region
        int offset    = idx - ADDR_AMBIENT;                            // byte offset within the ambient block
        int n         = offset >> 2;                                   // which LED (4 bytes per LED)
        int component = offset % 4;                                    // which byte within that LED's 4-byte record

        if (!BIT_TEST(EE_AmbientChanged, n)) {                         // this LED's ambient colour isn't dirty
            EE::State.Index += 4 - component;                          // skip the rest of this LED's record
            return;                                                     // done for this tick
        }

        uint8_t value;                                                  // the byte to write
        if (component == 0) {                                          // red channel
            value = LED::State.AmbientBackgroundColor[n].r;            // read the stored ambient red channel
        } else if (component == 1) {                                   // green channel
            value = LED::State.AmbientBackgroundColor[n].g;            // read the stored ambient green channel
        } else if (component == 2) {                                   // blue channel
            value = LED::State.AmbientBackgroundColor[n].b;            // read the stored ambient blue channel
        } else {                                                        // brightness byte
            value = LED::State.AmbientBackgroundBrightness[n];         // read the stored ambient brightness
        }
        if (!w(idx, value)) g_writeHadError = true;                    // write the byte, flag on failure

        EE::State.Index++;                                              // advance to the next address
        return;                                                         // done for this tick
    }

    // 4. Ambilight (UDPRAW - 4 bytes) - delta: write only if changed
    if (idx < ADDR_MOTION) {                                           // still within the ambilight region
        if (!EE_UdpChanged) {                                           // ambilight colour isn't dirty
            EE::State.Index = ADDR_MOTION;                              // skip the whole 4-byte block
            return;                                                     // done for this tick
        }

        int component = idx - ADDR_UDP;                                // which byte within the 4-byte record
        uint8_t value;                                                  // the byte to write
        if (component == 0) {                                          // red channel
            value = LED::State.StreamColor.r;                          // read the stream red channel
        } else if (component == 1) {                                   // green channel
            value = LED::State.StreamColor.g;                          // read the stream green channel
        } else if (component == 2) {                                   // blue channel
            value = LED::State.StreamColor.b;                          // read the stream blue channel
        } else {                                                        // brightness byte
            value = LED::State.StreamBrightness;                       // read the stream brightness
        }
        if (!w(idx, value)) g_writeHadError = true;                    // write the byte, flag on failure

        EE::State.Index++;                                              // advance to the next address
        return;                                                         // done for this tick
    }

    // 5. Motion colour (3 bytes) - delta: write only if changed
    if (idx < ADDR_MAX) {                                               // still within the motion colour region
        if (!EE_MotionChanged) {                                        // motion colour isn't dirty
            EE::State.Index = ADDR_MAX;                                 // skip the whole 3-byte block
            return;                                                     // done for this tick
        }

        int component = idx - ADDR_MOTION;                             // which byte within the 3-byte record
        uint8_t colorByte = (component == 0) ? MOTION::State.Color.r : // red channel
                            (component == 1) ? MOTION::State.Color.g : MOTION::State.Color.b; // green or blue channel
        if (!w(idx, colorByte)) g_writeHadError = true;                // write the byte, flag on failure

        EE::State.Index++;                                              // advance to the next address
        return;                                                         // done for this tick
    }

    // --- DONE ---
    DLOG_EE("chunked write cycle done, hadError=[%d]", (int)g_writeHadError); // log the cycle's completion
    SCHED::KillId(EE::State.tID);                                       // stop this task
    EE::State.tID = SCHED::TASK_ID_NONE;   // else "save pending" reads true forever

    // Clear all change flags - always, even on a partial failure, so a bad
    // byte doesn't get retried forever and starve the rest of the settings.
    ClearAllChanges();                                                  // clear every dirty flag/bitmask
    writeSchemaAndCrc();                                                 // persist the fresh schema version + CRC16
    APP::Notify_Saved(g_writeHadError ? 1 : 0);                        // notify the app of the save result
}

/* ======================================================================= */
/* SETTINGS TABLE & HELPER FUNCTIONS                                       */
/* ======================================================================= */

const EE_SettingDef EE_SETTINGS_TABLE[EE_MEM_X] PROGMEM = {          // metadata for every setting, index-aligned with EE_SET[]/EEPROM
    { EE_TV_ON_EFF, "TV_ON_EFF", EE_TYPE_NUMERIC, 0 },                  // idx 0: TV-on effect index
    { EE_TV_OFF_EFF, "TV_OFF_EFF", EE_TYPE_NUMERIC, 1 },                // idx 1: TV-off effect index
    { EE_TV_OFF_TIME, "TV_OFF_TIME", EE_TYPE_NUMERIC, 2 },              // idx 2: TV-off step timing
    { EE_TV_BR_COM, "TV_BR_COM", EE_TYPE_NUMERIC, 3 },                  // idx 3: COM zone brightness
    { EE_TV_BR_UCOM, "TV_BR_UCOM", EE_TYPE_NUMERIC, 4 },                // idx 4: UCOM zone brightness
    { EE_TV_BR_BED, "TV_BR_BED", EE_TYPE_NUMERIC, 5 },                  // idx 5: BED zone brightness
    { EE_TV_BR_LAMP, "TV_BR_LAMP", EE_TYPE_NUMERIC, 6 },                // idx 6: LAMP zone brightness
    { EE_MOTION_BRIGHTNESS, "MOTION_BRIGHTNESS", EE_TYPE_NUMERIC, 7 },  // idx 7: motion-triggered brightness
    { EE_MOTION_ON_TIME, "MOTION_ON_TIME", EE_TYPE_NUMERIC, 8 },        // idx 8: motion hold duration
    { EE_UDPRAW_AMBILIGHT_BRIGHTNESS_MAX, "UDPRAW_AMBILIGHT_BR_MAX", EE_TYPE_NUMERIC, 9 }, // idx 9: ambilight brightness ceiling
    { EE_MOTION_RANDOM_COLOR, "MOTION_RANDOM_COLOR", EE_TYPE_ONOFF, 10 }, // idx 10: motion random-colour toggle
    { 11, "(unused)", EE_TYPE_NUMERIC, 11 },   // was OTHER_BR_CL_DEL - see id 23's comment below // idx 11: unused, reserved
    { 12, "(unused)", EE_TYPE_NUMERIC, 12 },   // was OTHER_BR_CL_INC // idx 12: unused, reserved
    { 13, "(unused)", EE_TYPE_NUMERIC, 13 },   // was OTHER_BRIGHTNESS_AUTO - see Globals.h's EE_Settings comment // idx 13: unused, reserved
    { EE_OTHER_TO_OFF_TIME, "OTHER_TO_OFF_TIME", EE_TYPE_NUMERIC, 14 }, // idx 14: TV-off timeout
    { EE_TV_RANDOM_COLOR_START, "TV_RANDOM_COLOR_START", EE_TYPE_NUMERIC, 15 }, // idx 15: TV-on startup colour mode
    { EE_MOTION_DIVIDE_BRIGHTNESS, "MOTION_DIVIDE_BRIGHTNESS", EE_TYPE_ONOFF, 16 }, // idx 16: motion brightness-divide toggle
    { EE_TV_BR_TV, "TV_BR_TV", EE_TYPE_NUMERIC, 17 },                   // idx 17: TV ring zone brightness
    { EE_MOTION_RENEW_COLOR_TIME, "MOTION_RENEW_COLOR_TIME", EE_TYPE_NUMERIC, 18 }, // idx 18: motion colour-renew interval
    { EE_MOTION_AUTO_OFF_TIME, "MOTION_AUTO_OFF_TIME", EE_TYPE_NUMERIC, 19 }, // idx 19: motion auto-off timeout
    { EE_MOTION_ON_EFF, "MOTION_ON_EFFECT", EE_TYPE_NUMERIC, 20 },      // idx 20: motion-on effect index
    { EE_OTHER_AMBIENT_MODE_TIME, "OTHER_AMBIENT_MODE_TIME", EE_TYPE_NUMERIC, 21 }, // idx 21: ambient mode timing
    { EE_OTHER_LED_FPS, "OTHER_LED_FPS", EE_TYPE_NUMERIC, 22 },         // idx 22: LED refresh FPS preset
    // ids 23-26 (was TV_ON/OFF_BR_CL_DEL/INC), 27-28 (was MOTION_BR_CL_DEL/
    // INC), 29-30 (was UDPRAW_BR_CL_DEL/INC) - kept as positional
    // placeholders, not removed: this table is dense and index-aligned
    // (getDefByIndex() returns EE_SETTINGS_TABLE[index] directly), so
    // deleting an entry would shift every later id out of alignment with
    // its own byte in EE_SET[]/EEPROM. Led.cpp's dynamicInc() + the shared
    // SMOOTH_CHANGE_TICK_MS constant replaced what all of these drove.
    { 23, "(unused)", EE_TYPE_NUMERIC, 23 },                            // idx 23: unused, positional placeholder
    { 24, "(unused)", EE_TYPE_NUMERIC, 24 },                            // idx 24: unused, positional placeholder
    { 25, "(unused)", EE_TYPE_NUMERIC, 25 },                            // idx 25: unused, positional placeholder
    { 26, "(unused)", EE_TYPE_NUMERIC, 26 },                            // idx 26: unused, positional placeholder
    { 27, "(unused)", EE_TYPE_NUMERIC, 27 },                            // idx 27: unused, positional placeholder
    { 28, "(unused)", EE_TYPE_NUMERIC, 28 },                            // idx 28: unused, positional placeholder
    { 29, "(unused)", EE_TYPE_NUMERIC, 29 },                            // idx 29: unused, positional placeholder
    { 30, "(unused)", EE_TYPE_NUMERIC, 30 },                            // idx 30: unused, positional placeholder
    { EE_HB_DUAL_COLOR, "HB_DUAL_COLOR", EE_TYPE_ONOFF, 31 },           // idx 31: HB dual-colour toggle
    { EE_HB_EFFECT, "HB_EFFECT", EE_TYPE_NUMERIC, 32 },                 // idx 32: HB idle effect index
    { EE_HB_EFFECT_SPEED, "HB_EFFECT_SPEED", EE_TYPE_NUMERIC, 33 },     // idx 33: HB idle effect speed
    { EE_TV_ON_HB_EFF, "TV_ON_HB_EFFECT", EE_TYPE_NUMERIC, 34 },        // idx 34: TV-on HB helper effect index
    { EE_DIF_EFFECT,      "DIF_EFFECT",      EE_TYPE_NUMERIC, 35 },     // idx 35: diffuser effect index
    { EE_DIF_MODE_TV,      "DIF_MODE_TV",      EE_TYPE_NUMERIC, 36 },   // idx 36: diffuser mode for TV trigger
    { EE_DIF_MODE_MOTION,  "DIF_MODE_MOTION",  EE_TYPE_NUMERIC, 37 },   // idx 37: diffuser mode for motion trigger
    { EE_DIF_MODE_UDPRAW,  "DIF_MODE_UDPRAW",  EE_TYPE_NUMERIC, 38 },   // idx 38: diffuser mode for ambilight trigger
    { EE_DIF_MODE_AMBIENT, "DIF_MODE_AMBIENT", EE_TYPE_NUMERIC, 39 },   // idx 39: diffuser mode for ambient-mode trigger
    /* -- expansion block 40-49 -- */
    { EE_DIF_IDLE_WAIT_MIN, "DIF_IDLE_WAIT_MIN", EE_TYPE_NUMERIC, 40 }, // idx 40: diffuser idle-pulse wait duration
    { EE_DIF_IDLE_ON_MIN,   "DIF_IDLE_ON_MIN",   EE_TYPE_NUMERIC, 41 }, // idx 41: diffuser idle-pulse on duration
    { EE_DIF_IDLE_MODE,     "DIF_IDLE_MODE",     EE_TYPE_NUMERIC, 42 }, // idx 42: diffuser idle-pulse dispense mode
    { EE_DIF_BRIGHTNESS, "DIF_BRIGHTNESS", EE_TYPE_NUMERIC, 43 },       // idx 43: diffuser brightness
    { EE_DIF_SPEED,      "DIF_SPEED",      EE_TYPE_NUMERIC, 44 },       // idx 44: diffuser effect speed
    { EE_HB_BRIGHTNESS, "HB_BRIGHTNESS", EE_TYPE_NUMERIC, 45 },         // idx 45: HB dual-colour brightness
    { 46, "RESERVED_46", EE_TYPE_NUMERIC, 46 },                         // idx 46: reserved for future use
    { 47, "RESERVED_47", EE_TYPE_NUMERIC, 47 },                         // idx 47: reserved for future use
    { 48, "RESERVED_48", EE_TYPE_NUMERIC, 48 },                         // idx 48: reserved for future use
    { 49, "RESERVED_49", EE_TYPE_NUMERIC, 49 }                          // idx 49: reserved for future use
};

/**
 * Clear all EEPROM change tracking after a successful write.
 *
 * @returns void — clears every dirty flag/bitmask as a side effect.
 */
void ClearAllChanges() {                                             // clears every EEPROM change-tracking flag
    memset(EE_Changed, 0, sizeof(EE_Changed));                        // clear the settings dirty bitmask
    BIT_CLEAR_ALL(EE_ColorChanged, sizeof(EE_ColorChanged));          // clear the LED colour dirty bitmask
    BIT_CLEAR_ALL(EE_AmbientChanged, sizeof(EE_AmbientChanged));      // clear the ambient colour dirty bitmask
    EE_UdpChanged = false;                                             // clear the ambilight colour dirty flag
    EE_MotionChanged = false;                                          // clear the motion colour dirty flag
}

/**
 * Get setting value with type checking - returns 0 for an out-of-range id
 * (no defaults table exists to fall back to, see Read()'s header note).
 *
 * @param settingId Setting id to read.
 * @returns The in-RAM value, or 0 if settingId is out of range.
 */
uint8_t Get(uint8_t settingId) {                                    // returns the in-RAM setting value with bounds check
    if (settingId >= EE_MEM_X) {                                       // out-of-range id
        return 0;                                                       // safe default
    }
    return EE_SET[settingId];                                          // the live in-RAM value
}

/**
 * Returns the number of settings currently marked as changed.
 *
 * @returns Number of settings marked as changed.
 */
int getChangedCount() {                                              // counts how many settings are marked as changed
    int count = 0;                                                     // running count
    for (int i = 0; i < EE_MEM_X; i++) {                                // walk every setting
        if (IsChanged(i)) count++;                                     // count it if dirty
    }
    return count;                                                      // the total dirty count
}

/**
 * Finds the setting definition matching a given id.
 *
 * @param settingId Setting id to search for.
 * @returns Pointer to EE_SettingDef, or nullptr if not found. O(EE_MEM_X).
 */
const EE_SettingDef* getDef(uint8_t settingId) {                    // finds a setting's definition by id
    for (int i = 0; i < EE_MEM_X; i++) {                                // walk the settings table
        const EE_SettingDef* def = &EE_SETTINGS_TABLE[i];              // this entry
        if (def->id == settingId) {                                     // id matches
            return def;                                                 // found it
        }
    }
    return nullptr;                                                    // no match found
}

/**
 * Returns the setting definition at a given table index.
 *
 * @param index Table index, 0..EE_MEM_X-1.
 * @returns Pointer to the EE_SettingDef at the given array index (0-49).
 */
const EE_SettingDef* getDefByIndex(uint8_t index) {                 // returns a setting definition at a table index
    if (index >= EE_MEM_X) return nullptr;                            // out of range
    return &EE_SETTINGS_TABLE[index];                                  // direct index lookup
}

/**
 * Returns a setting's display name string.
 *
 * @param settingId Setting id to look up.
 * @returns Setting name string (in PROGMEM), or nullptr if not found.
 */
const char* getName(uint8_t settingId) {                            // returns a setting's name string
    const EE_SettingDef* def = getDef(settingId);                     // find the matching definition
    return def ? def->name : nullptr;                                  // its name, or null if not found
}

/**
 * Checks whether a setting name starts with one of the known group prefixes.
 *
 * @param name Setting name to check.
 * @returns True when a setting name starts with one of EE_GROUPS.
 */
bool InAnyGroup(const char* name) {                                 // checks if name starts with a known group prefix
    for (uint8_t g = 0; g < EE_GROUP_COUNT; g++) {                     // walk every known group prefix
        const char* groupPrefix = (const char*)pgm_read_ptr(&EE_GROUPS[g]); // read this prefix out of PROGMEM
        if (strncmp(name, groupPrefix, strlen(groupPrefix)) == 0) return true; // name starts with this prefix
    }
    return false;                                                      // no group prefix matched
}

/**
 * Checks whether the setting at a given array index has been marked as
 * changed since the last successful write.
 *
 * @param index Table index to check, 0..EE_MEM_X-1.
 * @returns true if the setting at this array index (0-49) has been marked as changed.
 */
bool IsChanged(uint8_t index) {                                     // checks if the setting at index is marked changed
    if (index >= EE_MEM_X) {                                           // out of range
        return false;                                                   // never changed
    }
    return BIT_TEST(EE_Changed, index);                               // test the dirty bit
}

/**
 * Logs one setting with its type-appropriate value (ON/OFF for a switch,
 * numeric otherwise).
 *
 * @param def The setting's definition, or null (no-op).
 * @returns void — logs the setting's value as a side effect.
 */
void LogSetting(const EE_SettingDef* def) {                         // logs one setting's type-appropriate value
    if (!def) return;                                                  // nothing to log
    uint8_t value = EE::Get(def->id);                                  // this setting's current value
    if (def->type == EE_TYPE_ONOFF) {                                  // it's a boolean switch
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "LogSetting", "%s [%s]", def->name, (value) ? "ON" : "OFF"); // log as ON/OFF
    } else {                                                            // it's a numeric setting
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "LogSetting", "%s [%d]", def->name, value); // log as a number
    }
}

/**
 * Flags a LED's ambient colour byte as changed, pending an EEPROM write.
 *
 * @param ledIndex LED index to flag.
 * @returns void — sets the ambient dirty bit as a side effect.
 */
void MarkAmbientChanged(uint8_t ledIndex) {                         // flags a LED's ambient colour bit as changed
    if (ledIndex < LED_NUM) {                                          // valid LED index
        BIT_SET(EE_AmbientChanged, ledIndex);                          // set its dirty bit
    }
}

/**
 * Flags a settings-table index as changed, pending an EEPROM write.
 *
 * @param index Settings-table index to flag.
 * @returns void — sets the settings dirty bit as a side effect.
 */
void MarkChanged(uint8_t index) {                                   // flags a settings-table index as changed
    if (index < EE_MEM_X) {                                            // valid settings index
        BIT_SET(EE_Changed, index);                                    // set its dirty bit
    }
}

/**
 * Flags a LED's stored colour byte as changed, pending an EEPROM write.
 *
 * @param ledIndex LED index to flag.
 * @returns void — sets the colour dirty bit as a side effect.
 */
void MarkColorChanged(uint8_t ledIndex) {                           // flags a LED's stored colour bit as changed
    if (ledIndex < LED_NUM) {                                          // valid LED index
        BIT_SET(EE_ColorChanged, ledIndex);                            // set its dirty bit
    }
}

/**
 * Flags the motion colour block as changed, pending an EEPROM write.
 *
 * @returns void — sets EE_MotionChanged as a side effect.
 */
void MarkMotionChanged() {                                          // flags the motion colour block as changed
    EE_MotionChanged = true;                                          // set the dirty flag
}

/**
 * Flags the ambilight (UDPRAW) colour block as changed, pending an EEPROM write.
 *
 * @returns void — sets EE_UdpChanged as a side effect.
 */
void MarkUdpChanged() {                                             // flags the ambilight colour block as changed
    EE_UdpChanged = true;                                             // set the dirty flag
}

/* ------------------------------------------------------------------------ */
/* EE                                                                        */
/* EEPROM persistence - settings table read/write, LED/ambient/motion colour */
/* ------------------------------------------------------------------------ */

/**
 * Read all persisted data from EEPROM into live structs on startup.
 * Reads settings -> LED colours/brightness -> ambient -> UDPRAW -> motion
 * colour, in that fixed order.
 *
 * Schema-version + CRC16 gate (new vs. the original, 00_PLAN.md SS4.2/
 * SS4.3): if the stored schema doesn't match or the CRC over the region
 * doesn't verify (virgin flash, a corrupted write, or an unmigratable
 * older schema), the read is skipped entirely and every RAM-side struct
 * is left at its already-zero-initialized state rather than loading
 * garbage bytes - R15 (00_PLAN.md SS9) is still an open ruling on whether
 * a real per-setting factory-default table should exist; until it does,
 * "zero" is the only safe fallback this rewrite can produce on its own,
 * same call the Diffuser's Usage.cpp port made for its own EEPROM block.
 *
 * Deliberately does NOT persist a fresh schema/CRC over that zeroed RAM
 * state (unlike the Diffuser's Usage.cpp port, and unlike an earlier
 * version of this function). Doing so converts a one-boot "couldn't trust
 * what's on flash" read into a permanent fact: the next boot's CRC check
 * would then pass against the zeroed data, silently confirming data loss
 * as the new normal instead of surfacing it. Confirmed to actually
 * happen: reflashing the sketch disturbed this board's flash-emulated
 * EEPROM region, the very next boot's mismatch hit this branch, and the
 * auto-persist erased a real, populated settings block. Leaving the
 * stored schema/CRC untouched means every later mismatched boot keeps
 * re-defaulting RAM to zero (safe - never garbage) without destroying
 * whatever the real bytes on flash still are, and a real settings change
 * (WriteTime()/Write()) is what actually earns a fresh persisted CRC.
 *
 * Call once in setup() after LED::Setup() and before the main loop. Does
 * not write to hardware LEDs - call LED::Setup() first so arrays are
 * sized.
 *
 * @returns void — loads every persisted struct from EEPROM as a side effect.
 */
void Read() {                                                        // loads all persisted data from EEPROM after schema/CRC check
    uint8_t schemaVer = EEPROM.read(EE_ADDR_SCHEMA_VER);              // stored schema version byte
    uint16_t storedCrc; EEPROM.get(EE_ADDR_CRC16, storedCrc);         // stored CRC16 over the region
    bool crcOk = (computeEepromCrc() == storedCrc);                   // whether the live region matches the stored CRC

    DLOG_EE("schema stored=[%d] expected=[%d] crcOk=[%d]", (int)schemaVer, (int)EE_SCHEMA_VERSION, (int)crcOk); // log the integrity check result

    if (schemaVer != EE_SCHEMA_VERSION || !crcOk) {                   // schema mismatch or CRC failure
        DLOG_EE("schema/CRC mismatch - defaulting RAM-side structs to zero for this boot only, NOT persisting over the stored data"); // log the fallback
        EE::State.BootMismatch = true;                                 // remember this boot hit the mismatch path
        memset(EE_SET, 0, sizeof(EE_SET));                              // zero the in-RAM settings mirror
        memset(LED::State.StoredColor, 0, LED_NUM * sizeof(CRGB));    // zero every LED's stored colour
        memset(LED::State.StoredBrightness, 0, LED_NUM * sizeof(LED::State.StoredBrightness[0])); // zero every LED's stored brightness
        memset(LED::State.AmbientBackgroundColor, 0, LED_NUM * sizeof(CRGB)); // zero every LED's ambient colour
        memset(LED::State.AmbientBackgroundBrightness, 0, LED_NUM * sizeof(LED::State.AmbientBackgroundBrightness[0])); // zero every LED's ambient brightness
        LED::State.StreamColor = CRGB();                                // zero the ambilight stream colour
        LED::State.StreamBrightness = 0;                                // zero the ambilight stream brightness
        MOTION::State.Color = CRGB();                                   // zero the motion colour

        return;                                                         // skip the real read entirely
    }

    int sEntry = EE_START_READ_INDEX;                                  // read cursor, starts at the settings region
    int tEntry = sEntry + EE_MEM_X;                                    // end of the settings region

    // 1. Settings
    for (int i = sEntry; i < tEntry; i++) {                            // walk every settings byte
        EE_SET[i - sEntry] = EEPROM.read(i);                            // load it into the in-RAM mirror
    }

    // 2. Colour data (4-byte chunks)
    sEntry = tEntry - 1;                                                // rebase the cursor (note: off-by-one preserved from original)
    tEntry = sEntry + (LED_NUM << 2);                                   // end of the colour region

    for (int i = sEntry, n = 0; i < tEntry; i += 4, n++) {              // walk every LED's 4-byte colour record
        LED::State.StoredColor[n].r = EEPROM.read(i + 1);               // load the red channel
        LED::State.StoredColor[n].g = EEPROM.read(i + 2);               // load the green channel
        LED::State.StoredColor[n].b = EEPROM.read(i + 3);               // load the blue channel
        LED::State.StoredBrightness[n] = EEPROM.read(i + 4);            // load the brightness
    }

    // 3. Ambient data (4-byte chunks)
    sEntry = tEntry;                                                    // rebase the cursor to the ambient region
    tEntry = sEntry + (LED_NUM << 2);                                   // end of the ambient region

    for (int i = sEntry, n = 0; i < tEntry; i += 4, n++) {              // walk every LED's 4-byte ambient record
        LED::State.AmbientBackgroundColor[n].r = EEPROM.read(i + 1);    // load the ambient red channel
        LED::State.AmbientBackgroundColor[n].g = EEPROM.read(i + 2);    // load the ambient green channel
        LED::State.AmbientBackgroundColor[n].b = EEPROM.read(i + 3);    // load the ambient blue channel
        LED::State.AmbientBackgroundBrightness[n] = EEPROM.read(i + 4); // load the ambient brightness
    }

    // 4. Ambilight (UDPRAW)
    sEntry = tEntry;                                                    // rebase the cursor to the ambilight region

    for (int i = 0; i < 4; i++) {                                       // walk the 4-byte ambilight record
        if (i == 0) LED::State.StreamColor.r = EEPROM.read(sEntry + i + 1); // load the stream red channel
        else if (i == 1) LED::State.StreamColor.g = EEPROM.read(sEntry + i + 1); // load the stream green channel
        else if (i == 2) LED::State.StreamColor.b = EEPROM.read(sEntry + i + 1); // load the stream blue channel
        else LED::State.StreamBrightness = EEPROM.read(sEntry + i + 1); // load the stream brightness
    }

    // 5. Motion colour
    sEntry += 4;                                                        // rebase the cursor to the motion colour region

    uint8_t colorComponents[3];                                         // scratch buffer for the 3 colour bytes
    for (int i = 0; i < 3; i++) {                                       // walk the 3-byte motion colour record
        colorComponents[i] = EEPROM.read(sEntry + i + 1);                // load this channel
    }
    MOTION::State.Color.r = colorComponents[0];                        // apply the loaded red channel
    MOTION::State.Color.g = colorComponents[1];                        // apply the loaded green channel
    MOTION::State.Color.b = colorComponents[2];                        // apply the loaded blue channel
}

/**
 * Cross-boot EEPROM persistence self-test. Verifies the pattern written on
 * the PREVIOUS boot actually survived to this boot (real flash
 * persistence, not just an in-RAM echo) before writing a fresh pattern
 * for the NEXT boot to check. Always prints its result, unconditionally -
 * a diagnostic, not a debug-gated log line. Call once in setup(), after
 * EE::Read().
 *
 * @returns void — verifies the previous pattern and writes a new one as a side effect.
 */
void SelfTest() {                                                    // verifies cross-boot EEPROM persistence pattern
    const int addr = EEPROM.length() - MQTTCRED_BLOCK_SIZE - EE_TEST_BLOCK_SIZE; // fixed test-block address, anchored from the end

    uint8_t bootNum;                                                    // the boot counter encoded in the previous pattern
    bool ok = true;                                                     // whether the previous pattern verified correctly
    if (EEPROM.read(addr) == EE_TEST_MAGIC) {                          // a previous pattern exists
        bootNum = EEPROM.read(addr + 1);                                // read the boot counter it was written with
        const uint8_t expected[4] = {                                   // the pattern that boot should have written
            (uint8_t)(bootNum ^ 0x55), (uint8_t)(bootNum + 1),        // first two check bytes derived from the boot number
            (uint8_t)~bootNum,         (uint8_t)(bootNum * 3)         // last two check bytes
        };
        for (int i = 0; i < 4; i++) {                                    // verify each of the 4 pattern bytes
            uint8_t actual = EEPROM.read(addr + 2 + i);                  // the actual byte currently in EEPROM
            if (actual != expected[i]) {                                 // mismatch - persistence failed
                ok = false;                                               // mark the test as failed
                APP::termMsgLog(APP_LOG_ERR, APP_SRC_EE, "EE", "SelfTest", "byte[%d] boot#%d expected[%d] got[%d]", i, bootNum, expected[i], actual); // log the specific mismatch
            }
        }
        APP::termMsgLog(ok ? APP_LOG_INF : APP_LOG_ERR, APP_SRC_EE, "EE", "SelfTest", "boot #%d pattern %s across reboot", bootNum, ok ? "PASS - survived" : "FAILED - lost"); // log the overall result
        bootNum++;                                                       // advance the counter for the next pattern
    } else {                                                             // no previous pattern found - first boot ever
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "SelfTest", "first boot ever - no previous pattern to verify"); // log that nothing to verify
        bootNum = 0;                                                     // start the counter at 0
    }

    // Each w() call must always run regardless of any earlier one's result -
    // && short-circuits, which would otherwise skip later writes entirely
    // the moment one call falsely reported failure.
    bool writeOk = true;                                                // whether every byte of the new pattern wrote successfully
    if (!w(addr,     EE_TEST_MAGIC))          writeOk = false;          // write the validity marker
    if (!w(addr + 1, bootNum))                writeOk = false;          // write the boot counter
    if (!w(addr + 2, bootNum ^ 0x55))          writeOk = false;          // write pattern byte 0
    if (!w(addr + 3, bootNum + 1))             writeOk = false;          // write pattern byte 1
    if (!w(addr + 4, (uint8_t)~bootNum))       writeOk = false;          // write pattern byte 2
    if (!w(addr + 5, bootNum * 3))             writeOk = false;          // write pattern byte 3
    if (!writeOk) {                                                      // any byte failed to write
        APP::termMsgLog(APP_LOG_ERR, APP_SRC_EE, "EE", "SelfTest", "failed writing boot #%d pattern for next-boot check", bootNum); // log the write failure
    }
}

/**
 * Single-shot raw EEPROM dump - every used byte, read directly from flash
 * (not the RAM copies EE::Read() loaded). One line per record:
 *   SET <index> <value>                        x EE_MEM_X
 *   LEDCOLOR <n> <r> <g> <b> <brightness>       x LED_NUM
 *   AMBIENT <n> <r> <g> <b> <brightness>        x LED_NUM
 *   UDPRAW <r> <g> <b> <brightness>
 *   MOTION <r> <g> <b>
 *   MQTTCRED <configured|not-configured>        (never prints credentials)
 * A real backup/restore reference, not a status snapshot - reads flash
 * directly rather than whatever's live in RAM. Triggered via the debug
 * interface's EEPROM-backup command.
 *
 * @returns void — dumps every used EEPROM byte as log lines as a side effect.
 */
void DumpBackup() {                                                  // dumps every used EEPROM byte as log lines
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "===== EEPROM_BACKUP_BEGIN ====="); // begin marker

    for (int i = 0; i < EE_MEM_X; i++) {                                // walk every setting
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "SET %d %d", i, EEPROM.read(EE_ADDR_SET + i)); // dump this setting's raw byte
    }
    for (int n = 0; n < LED_NUM; n++) {                                  // walk every LED's colour record
        const int base = EE_ADDR_COLOR + (n << 2);                       // this LED's record base address
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "LEDCOLOR %d %d %d %d %d", n,
            EEPROM.read(base), EEPROM.read(base + 1), EEPROM.read(base + 2), EEPROM.read(base + 3)); // dump r/g/b/brightness
    }
    for (int n = 0; n < LED_NUM; n++) {                                  // walk every LED's ambient record
        const int base = EE_ADDR_AMBIENT + (n << 2);                     // this LED's ambient record base address
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "AMBIENT %d %d %d %d %d", n,
            EEPROM.read(base), EEPROM.read(base + 1), EEPROM.read(base + 2), EEPROM.read(base + 3)); // dump r/g/b/brightness
    }
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "UDPRAW %d %d %d %d",
        EEPROM.read(EE_ADDR_UDP), EEPROM.read(EE_ADDR_UDP + 1), EEPROM.read(EE_ADDR_UDP + 2), EEPROM.read(EE_ADDR_UDP + 3)); // dump the ambilight record
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "MOTION %d %d %d",
        EEPROM.read(EE_ADDR_MOTION), EEPROM.read(EE_ADDR_MOTION + 1), EEPROM.read(EE_ADDR_MOTION + 2)); // dump the motion colour record

    const int mqttBase = EEPROM.length() - MQTTCRED_BLOCK_SIZE;         // MQTT credential block's base address
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "MQTTCRED %s",
        (EEPROM.read(mqttBase) == MQTTCRED_MAGIC) ? "configured" : "not-configured"); // report configured status only, never the credentials

    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", "DumpBackup", "===== EEPROM_BACKUP_END ====="); // end marker
}

/**
 * Set setting value and mark as changed for delta sync. No bounds
 * validation (caller's responsibility). Call WriteTime() to persist.
 * No-ops (value already matches) don't mark changed - found via the
 * per-module verbose logging audit: writing the same value repeatedly
 * (e.g. a UI round-tripping the value it just read) was unconditionally
 * rescheduling the chunked EEPROM write and resetting its EE_SAVE_TIME
 * debounce every time, for no actual change.
 *
 * @param settingId Setting id to set.
 * @param value     New value.
 * @returns true if the setting id exists, false if out of range.
 */
bool Set(uint8_t settingId, uint8_t value) {                       // sets a setting value, marks changed if actually different
    if (settingId >= EE_MEM_X) {                                       // out-of-range id
        return false;                                                    // report failure
    }
    if (EE_SET[settingId] == value) {                                  // value unchanged
        return true;                                                     // report success, but don't mark dirty
    }
    EE_SET[settingId] = value;                                          // commit the new value
    MarkChanged(settingId);                                             // mark it dirty for the next write cycle
    return true;                                                        // report success
}

/**
 * Write one byte to EEPROM with readback verification. Uses
 * EEPROM.update() (only writes if the value changed) then reads back to
 * confirm the write succeeded.
 *
 * @param index EEPROM address to write.
 * @param value Value to write (narrowed to a uint8_t).
 * @returns true if the readback matches, false on write failure.
 */
bool w(int index, int value) {                                      // writes one EEPROM byte with readback verification
    DLOGV_EE("write index [%d] = [%d]", index, value);                 // verbose log of the write attempt
    EEPROM.update(index, value);                                        // write only if the value actually changed

    // EEPROM.update() narrows value to a uint8_t on write, so the
    // comparison must too - a caller passing a computed value outside
    // 0-255 (e.g. ~someUint8, which promotes to a negative int) would
    // otherwise always mismatch here even though the byte itself was
    // written correctly.
    const uint8_t expected = (uint8_t)value;                           // the value as actually written (narrowed)
    const uint8_t readback = EEPROM.read(index);                       // read the byte back
    if (readback != expected) {                                        // mismatch - the write genuinely failed
        // Unconditional (not gated behind ENABLE_LOG_EEPROM in the
        // original) - a real write failure the user should always see.
        APP::termMsgLog(APP_LOG_ERR, APP_SRC_EE, "EE", "w", "error at index [%d], wanted [%d], readback [%d]", index, expected, readback); // log the failure
        return false;                                                    // report failure
    }
    return true;                                                        // report success
}

/**
 * DIAG_HEALTH CAT_EE - logs this module's full state: config, write
 * cursor/task, every dirty flag (settings/UDP/motion/per-LED colour/
 * ambient), and the complete settings table (id/name/value).
 *
 * @returns void — logs the EEPROM diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "==== EEPROM  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "Start index [%d] slots [%d]", EE_START_READ_INDEX, EE_MEM_X); // report start index, slots
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "Save after [%lu] s chunk delay [%d] ms", EE_SAVE_TIME / 1000, EE_SAVE_DELAY_BETWEEN_CHUNKS); // report save after, chunk delay
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "Schema version [%d] CRC addr [%d]", EE_SCHEMA_VERSION, EE_ADDR_CRC16); // report schema version, CRC addr

    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "==== EEPROM  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "Write cursor [%d] task id [%d] boot mismatch [%s]", // report write cursor, task id, boot mismatch
        EE::State.Index, (int)EE::State.tID, EE::State.BootMismatch ? "ON" : "OFF");
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "Changed settings [%d] of [%d]", EE::getChangedCount(), EE_MEM_X); // report changed settings of
    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "UDP block [%s] motion block [%s]", EE_UdpChanged ? "ON" : "OFF", EE_MotionChanged ? "ON" : "OFF"); // report UDP block, motion block

    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "==== EEPROM  dirty settings ===="); // section header
    for (int i = 0; i < EE_MEM_X; i++) {                              // every setting
        if (!EE::IsChanged((uint8_t)i)) continue;                     // already saved, skip
        const EE_SettingDef *def = EE::getDefByIndex((uint8_t)i);     // its name and type
        APP::termMsgLog(APP_LOG_WRN, APP_SRC_EE, "EE", __func__, "  [%d] %s", i, def ? def->name : "UNKNOWN"); // report one unsaved setting
    }
    LED::DebugBitmaskLine("Dirty colour", EE_ColorChanged);           // LEDs whose colour is not saved yet
    LED::DebugBitmaskLine("Dirty ambient", EE_AmbientChanged);        // LEDs whose ambient colour is not saved yet

    APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "==== EEPROM  settings table (%d) ====", EE_MEM_X); // section header
    for (int i = 0; i < EE_MEM_X; i++) {                              // every setting
        const EE_SettingDef *def = EE::getDefByIndex((uint8_t)i);     // its name and type
        if (!def) continue;                                           // no table entry, skip
        APP::termMsgLog(APP_LOG_INF, APP_SRC_EE, "EE", __func__, "  id=[%d] %-24s = %d%s", // report one setting with its value
            (int)def->id, def->name, (int)EE::Get(def->id), def->type == EE_TYPE_ONOFF ? (EE::Get(def->id) ? " [ON]" : " [OFF]") : "");
    }
}

} // namespace EE
