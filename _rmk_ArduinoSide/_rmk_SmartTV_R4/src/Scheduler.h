#pragma once                                                          // include this header only once per source file
/**
 * File: Scheduler.h
 * Description: Minimal cooperative task scheduler, replacing the external
 *              TaskJockeyMod dependency (see _rmk_docs/00_PLAN.md SS9 R10:
 *              its internals were never reviewed - task-count limits, RAM
 *              footprint, and AddTask failure modes were all unknowns this
 *              32KB-budget rewrite shouldn't inherit blind).
 *
 *              Fixes the #1 architectural fragility the audit found
 *              (00_PLAN.md SS1, SS9 R14): the original firmware shares ONE
 *              global TASK/HB::State step struct across nearly every
 *              animation/transition function, relying entirely on every
 *              effect-start site remembering to call
 *              KillTasksAvoidLocked() first. That contract was violated
 *              repeatedly in production (stuck-lit motion, brightness
 *              climbing back after a test, LEDs going silently black - see
 *              the changelog trail). Here, every task gets its OWN scratch
 *              slot (indexed by TaskId), so two tasks literally cannot
 *              stomp each other's step state even if the kill-discipline
 *              is ever violated again.
 *
 *              Callback signature intentionally kept as void(*)(TaskId) -
 *              same shape as the original - to keep the ported effect
 *              bodies close to their source; each callback's first line
 *              binds a local reference to its own scratch via Scratch(id)
 *              instead of touching a bare global, which is the only change
 *              most effect functions need (TASK.Phase -> S.phase etc).
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <stdint.h>                                                     // fixed-width integer types

namespace SCHED {                                                       // cooperative task scheduler subsystem namespace

typedef uint8_t TaskId;                                                 // opaque handle identifying a scheduled task
constexpr TaskId TASK_ID_NONE = 255;                                    // sentinel returned when a task cannot be created
constexpr uint8_t MAX_TASKS = 24;                                     // fixed capacity of the task slot table (15 permanent tasks at most + 9 for animations)

enum class Unit : uint8_t { MS, S };                                    // interval unit for AddTask()/SetInterval() - milliseconds or seconds

// Sentinel phase value effect state-machines set on their own Scratch.phase
// (or on HB::State.Phase) to mean "this animation has finished" - ported
// unchanged from the original TASK_Status::taskDone enumerator.
constexpr int32_t TASK_DONE = 99;                                       // phase value meaning "this task's effect has finished"

typedef void (*TaskFunc)(TaskId id);                                    // shared task-callback signature

// Per-task private step state - replaces the shared TASK/HB::State globals.
// Sized to the largest variant any ported effect actually needs (today:
// three ints, matching the original TASKx{Phase,ParamA,ParamB}).
struct Scratch {                                                        // one task's private animation-step state
    int32_t phase;                                                      // current phase/step of this task's state machine
    int32_t paramA;                                                     // task-specific scratch value A
    int32_t paramB;                                                     // task-specific scratch value B
};

// Register a new repeating or one-shot task.
// @param interval  Repeat interval (0 = run once, then auto-remove).
// @param startDelay  Delay before the first execution.
// @param locked  If true, survives KillAllUnlocked().
// @return Task id, or TASK_ID_NONE if the table is full (see MAX_TASKS).
TaskId AddTask(const char *source, const char *name, TaskFunc fn,
               Unit unit, uint32_t interval, uint32_t startDelay, bool locked); // registers a new task, returns its id or TASK_ID_NONE if full

void KillId(TaskId id);                                                 // removes one task by id
void KillAllUnlocked();                                                 // removes every task not marked locked
void ResetTime(TaskId id);              // restart the interval countdown from now
void SetInterval(TaskId id, Unit unit, uint32_t interval);             // changes a running task's repeat interval
bool IsTaskNameActive(const char *name);                                // true if any active task matches the given name
Scratch& ScratchFor(TaskId id);         // this task's private step state
void RunTasks(uint32_t now);            // call once per loop() iteration

// Diagnostics (mirrors the debug info TaskJockeyMod exposed - see PRNT::_Debug's _debug_task target).
uint8_t TaskCount();                                                    // number of tasks currently active
uint8_t MaxTaskCountEverSeen();                                         // high-water mark of simultaneous active tasks
uint32_t TotalTasksCreated();                                           // running total of tasks ever created since boot
TaskId TaskIdAt(uint8_t slot);                                          // returns the task id occupying a given slot
const char* TaskName(TaskId id);                                        // returns a task's registered name
void DumpActive();   // one termMsgLog line per active task - called by Debug() below (DIAG_HEALTH's CAT_TASK)
void Debug();        // DIAG_HEALTH CAT_TASK - logs counts + DumpActive(), see Diag.cpp

} // namespace SCHED
