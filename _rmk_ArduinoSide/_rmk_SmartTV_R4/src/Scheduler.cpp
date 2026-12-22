/**
 * File:        Scheduler.cpp
 * Description: Fixed-size cooperative task scheduler. Owns the task
 *              slot table (AddTask/KillId/KillAllUnlocked), interval
 *              re-arming and per-task private scratch state, the
 *              RunTasks() dispatcher called once per board loop(), and
 *              the DIAG_HEALTH TASK-category introspection helpers
 *              (DumpActive/TaskCount/TaskIdAt/TaskName).
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Scheduler.h"                                               // this file's own declarations
#include "Globals.h"                                                 // shared board state
#include "AppLink.h"                                                 // APP::termMsgLog (DumpActive())
#include <Arduino.h>                                                 // millis()
#include <string.h>                                                  // strcmp

namespace SCHED {                                                    // cooperative task scheduler namespace

struct TaskSlot {                                                     // one scheduler slot's full state
    bool     active   = false;                                        // true while this slot holds a live task
    bool     locked   = false;                                        // true if immune to KillAllUnlocked()
    bool     oneShot  = false;                                        // true if this task self-kills after its first run
    uint8_t  gen      = 0;                                            // bumped on every registration, tells a re-used slot from the original task
    const char *name  = nullptr;                                      // this task's registered display name
    TaskFunc fn        = nullptr;                                      // the function to call when due
    uint32_t intervalMs = 0;                                          // repeat interval, milliseconds
    uint32_t dueAt      = 0;                                           // millis() timestamp this task next fires
    Scratch  scratch    = {};                                          // this task's private per-task scratch state
};

static TaskSlot  g_slots[MAX_TASKS];                                 // the fixed-size task slot table
static uint8_t   g_taskCount = 0;                                    // current number of active slots
static uint8_t   g_maxTaskCountEverSeen = 0;                          // peak active-slot count observed, for diagnostics
static uint32_t  g_totalTasksCreated = 0;                             // lifetime count of AddTask() calls that succeeded

/**
 * Converts a seconds/milliseconds unit value into milliseconds.
 *
 * @param unit Unit::S (seconds) or Unit::MS (already milliseconds).
 * @param v    Value in the given unit.
 * @returns v converted to milliseconds.
 */
static inline uint32_t toMs(Unit unit, uint32_t v) {                // converts a seconds/ms unit value to milliseconds
    return (unit == Unit::S) ? v * 1000UL : v;                        // scale by 1000 only for seconds
}

/**
 * Registers a new task in the first free slot.
 *
 * @param source     Caller identity string, for the registration log line only.
 * @param name       Display name for this task.
 * @param fn         Function to call when due.
 * @param unit       Unit for interval/startDelay.
 * @param interval   Repeat interval (0 = one-shot, self-kills after first run).
 * @param startDelay Delay before the first run.
 * @param locked     True to make this task immune to KillAllUnlocked().
 * @returns The new task's id, or TASK_ID_NONE if the table is full.
 */
TaskId AddTask(const char *source, const char *name, TaskFunc fn,
               Unit unit, uint32_t interval, uint32_t startDelay, bool locked) { // registers a new task in the first free slot
    for (TaskId i = 0; i < MAX_TASKS; i++) {                          // scan for a free slot
        if (g_slots[i].active) continue;                               // slot in use, keep looking
        TaskSlot &s = g_slots[i];                                      // the free slot to populate
        s.active     = true;                                          // mark it live
        s.gen++;                                                      // new registration - invalidates any snapshot RunTasks() holds of the old one
        s.locked     = locked;                                         // apply the requested lock state
        s.name       = name;                                           // store the display name
        s.fn         = fn;                                             // store the function pointer
        s.intervalMs = toMs(unit, interval);                           // store the interval, converted to ms
        s.oneShot    = (interval == 0);                                 // interval 0 means "run once, then self-kill"
        s.dueAt      = millis() + toMs(unit, startDelay);              // compute the first due timestamp
        s.scratch    = Scratch{};                                      // reset this slot's scratch state to defaults

        g_taskCount++;                                                  // count this new active task
        g_totalTasksCreated++;                                          // count toward the lifetime total
        if (g_taskCount > g_maxTaskCountEverSeen) g_maxTaskCountEverSeen = g_taskCount; // track the new peak, if higher
        DLOGV_TASK("id=[%d] name=[%s] src=[%s] interval=[%lu] ms locked=[%d] count=[%d]",
            (int)i, name, source, (unsigned long)s.intervalMs, (int)locked, (int)g_taskCount); // verbose log of the registration
        return i;                                                       // return the newly-assigned slot id
    }
    DLOG_TASK("table FULL - could not register [%s] requested by [%s]", name, source); // log the registration failure
    return TASK_ID_NONE;  // table full - caller should treat like a failed registration
}

/**
 * Deactivates one task slot.
 *
 * @param id Task id to kill.
 * @returns void — deactivates the slot as a side effect.
 */
void KillId(TaskId id) {                                             // deactivates one task slot
    if (id == TASK_ID_NONE || id >= MAX_TASKS || !g_slots[id].active) return; // invalid or already-inactive id
    DLOGV_TASK("id=[%d] name=[%s]", (int)id, g_slots[id].name ? g_slots[id].name : "?"); // verbose log of the kill
    g_slots[id].active = false;                                        // deactivate the slot
    g_slots[id].fn = nullptr;                                          // drop the function reference
    if (g_taskCount > 0) g_taskCount--;                                // decrement the active count, guarded against underflow
}

/**
 * Kills every active, non-locked task.
 *
 * @returns void — kills every unlocked active task as a side effect.
 */
void KillAllUnlocked() {                                             // kills every active, non-locked task
    for (TaskId i = 0; i < MAX_TASKS; i++) {                          // walk every slot
        if (g_slots[i].active && !g_slots[i].locked) KillId(i);       // kill it if active and not locked
    }
}

/**
 * Restarts a task's interval countdown from now.
 *
 * @param id Task id to reset.
 * @returns void — updates the task's dueAt timestamp as a side effect.
 */
void ResetTime(TaskId id) {                                          // restarts a task's interval countdown from now
    if (id == TASK_ID_NONE || id >= MAX_TASKS || !g_slots[id].active) return; // invalid or inactive id
    g_slots[id].dueAt = millis() + g_slots[id].intervalMs;             // push the next-due timestamp out by one interval from now
}

/**
 * Changes a task's repeat interval.
 *
 * @param id       Task id to update.
 * @param unit     Unit for interval.
 * @param interval New repeat interval.
 * @returns void — updates the task's interval as a side effect.
 */
void SetInterval(TaskId id, Unit unit, uint32_t interval) {         // changes a task's repeat interval
    if (id == TASK_ID_NONE || id >= MAX_TASKS || !g_slots[id].active) return; // invalid or inactive id
    g_slots[id].intervalMs = toMs(unit, interval);                     // store the new interval, converted to ms
}

/**
 * Checks whether any active task has the given name.
 *
 * @param name Name to search for.
 * @returns true if any active task has this name.
 */
bool IsTaskNameActive(const char *name) {                           // checks if any active task has the given name
    for (TaskId i = 0; i < MAX_TASKS; i++) {                          // walk every slot
        if (g_slots[i].active && g_slots[i].name && strcmp(g_slots[i].name, name) == 0) return true; // match found
    }
    return false;                                                     // no match found
}

/**
 * Returns a reference to a task's private scratch state.
 *
 * @param id Task id whose scratch state to return.
 * @returns Reference to the task's Scratch struct, or a dummy for an invalid id.
 */
Scratch& ScratchFor(TaskId id) {                                     // returns a task's private scratch state reference
    static Scratch dummy;  // safety net for a stale/invalid id - never written back to a real task
    if (id == TASK_ID_NONE || id >= MAX_TASKS) return dummy;           // invalid id - return the safety-net dummy
    return g_slots[id].scratch;                                       // the real task's scratch state
}

/**
 * Runs every due task, re-arming repeating tasks before calling their
 * function (so a task may kill/re-add itself safely) and self-killing
 * one-shot tasks after they run (unless they already self-killed or
 * were replaced).
 *
 * @param now Current millis() timestamp.
 * @returns void — runs every due task as a side effect.
 */
void RunTasks(uint32_t now) {                                       // runs every due task, re-arms/self-kills as needed
    for (TaskId i = 0; i < MAX_TASKS; i++) {                          // walk every slot
        TaskSlot &s = g_slots[i];                                      // this slot
        if (!s.active) continue;                                       // skip inactive slots
        if ((int32_t)(now - s.dueAt) < 0) continue;                    // not due yet

        bool oneShot = s.oneShot;                                       // snapshot before the call, in case fn() mutates the slot
        TaskFunc fn = s.fn;                                           // snapshot the function pointer too
        const uint8_t gen = s.gen;                                    // snapshot the registration number too
        uint32_t drift = now - s.dueAt;   // how late this tick fired vs its due time
        if (!oneShot) s.dueAt = now + s.intervalMs;   // re-arm before calling - fn may kill/re-add itself

        // Per-tick trace, off by default (Verbose only) - fires once per
        // due task per RunTasks() pass, i.e. every scheduler tick for
        // every active interval task in the system.
        DLOGV_TASK("run id=[%d] name=[%s] oneShot=[%d] drift=[%lu] ms", (int)i, s.name ? s.name : "?", (int)oneShot, (unsigned long)drift); // verbose log of this run

        if (fn) fn(i);                                                  // call the task's function

        if (oneShot && s.active && s.gen == gen) KillId(i);           // end a one-shot, unless fn() already ended it or re-used this slot
    }
}

/**
 * Full active-task dump for DIAG_HEALTH's TASK category - one line per
 * currently active slot (id, name, locked/oneShot, interval, time until
 * next run). On-demand only (not gated behind DBG_TASK), same as every
 * other diag*() dump in AppLink.cpp.
 *
 * @returns void — logs one line per active task as a side effect.
 */
void DumpActive() {                                                  // logs one line per active task for diagnostics
    uint32_t now = millis();                                           // current timestamp, for the dueIn calculation
    for (TaskId i = 0; i < MAX_TASKS; i++) {                           // walk every slot
        TaskSlot &s = g_slots[i];                                      // this slot
        if (!s.active) continue;                                       // skip inactive slots
        int32_t dueIn = (int32_t)(s.dueAt - now);                      // signed time until this task's next run
        APP::termMsgLog(APP_LOG_INF, APP_SRC_TASK, "APP", "DiagTask",
            "id=[%d] name=[%s] locked=[%d] oneShot=[%d] interval=[%lu]ms dueIn=[%ld]ms",
            (int)i, s.name ? s.name : "?", (int)s.locked, (int)s.oneShot,
            (unsigned long)s.intervalMs, (long)dueIn);                 // log this task's full state
    }
}

/**
 * Returns the current active task count.
 *
 * @returns Current active task count.
 */
uint8_t TaskCount() { return g_taskCount; }                         // returns the current active task count

/**
 * Returns the peak active task count ever observed.
 *
 * @returns Peak active task count observed.
 */
uint8_t MaxTaskCountEverSeen() { return g_maxTaskCountEverSeen; }   // returns the peak active task count observed

/**
 * Returns the lifetime total number of tasks successfully created.
 *
 * @returns Lifetime total tasks created.
 */
uint32_t TotalTasksCreated() { return g_totalTasksCreated; }        // returns the lifetime total tasks created

/**
 * Returns the id of the nth currently-active task, in slot order.
 *
 * @param slot Zero-based index among currently-active tasks.
 * @returns The nth active task's id, or TASK_ID_NONE if slot is out of range.
 */
TaskId TaskIdAt(uint8_t slot) {                                      // returns the nth active task's id
    uint8_t seen = 0;                                                  // count of active slots seen so far
    for (TaskId i = 0; i < MAX_TASKS; i++) {                           // walk every slot in order
        if (!g_slots[i].active) continue;                              // skip inactive slots
        if (seen == slot) return i;                                    // this is the requested nth active slot
        seen++;                                                         // count this active slot
    }
    return TASK_ID_NONE;                                               // fewer than slot+1 active tasks exist
}

/**
 * Returns a task's registered display name.
 *
 * @param id Task id to look up.
 * @returns The task's name, or "?" if invalid/inactive/unnamed.
 */
const char* TaskName(TaskId id) {                                    // returns a task's registered display name
    if (id == TASK_ID_NONE || id >= MAX_TASKS || !g_slots[id].active) return "?"; // invalid or inactive id
    return g_slots[id].name ? g_slots[id].name : "?";                  // the name, or "?" if never set
}

/**
 * DIAG_HEALTH CAT_TASK - logs this module's full state: active/peak/
 * total-created task counts, plus a full active-task dump via
 * DumpActive().
 *
 * @returns void — logs the TASK diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TASK, "TASK", __func__, "==== SCHEDULER ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_TASK, "TASK", __func__, "Active [%d] peak [%d] total created [%lu]", // report active, peak, total created
        (int)TaskCount(), (int)MaxTaskCountEverSeen(), (unsigned long)TotalTasksCreated());
    DumpActive();                                                       // log every active task's details
}

} // namespace SCHED
