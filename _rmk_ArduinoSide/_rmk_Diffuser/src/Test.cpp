// File: Test.cpp
// Description: self-test command ("T", DIF_TEST_MODE builds only). Ported 1:1
//              from _FuZzAPP_Diffuser.ino's TEST namespace.
// Author: FuzzBC
// Date: 2026-08-27
#include "Test.h"                                                       // this module's own declarations (and DIF_TEST_MODE gate)
#ifdef DIF_TEST_MODE                                                  // test build only
#include "Globals.h"                                                    // extern global mode/buzzer/parfum state
#include "Log.h"                                                        // LOG::dbgPrintf()/dbgPrintln()
#include "ModeButton.h"                                                 // MODE::tickPinRelease()/tickModeTimeout()
#include "Buzzer.h"                                                     // BUZZ::tickBuzzer()
#include "Strip.h"                                                      // STRIP::tick*() effect/fade/chase/breathe functions
#include "Parfum.h"                                                     // PARFUM::tickParfum()
#include "Telnet.h"                                                     // TELNET::handleCmd()
#include "ProtoLink.h"                                                  // PROTOLINK::dispatchForTest()
#include "../_rmk_Diffuser_DEF.h"                                       // compile-time constants (MODE_MAX, MODE_CONFIRM_MS, ...)
#include <ArduinoOTA.h>                                                 // OTA handling, kept serviced during self-test pumping

namespace TEST {                                                      // self-test module

/**
 * Reports whether the mode-target/pending state has fully settled (no
 * mode-target sequence, press, or shutdown request still in flight).
 *
 * @returns True if settled; false if any mode-related operation is still pending.
 */
static bool modeSettled() {                                           // reports whether the mode-target/pending state has fully settled (no mode-target sequence, press, or shutdown request still in flight)
    return !g_modeTargetActive && !g_modePending && !g_shutdownCmdPending; // all three must be clear to consider the state settled
}

/** Keeps buzzer/mode/parfum/strip ticking for up to ms milliseconds (or
    until settled() says done) - runs the same tick functions loop() does,
    so a real buzzer confirmation during a test step still registers. */
/**
 * Runs the same tick functions the main loop() runs, for up to `ms`
 * milliseconds or until `settled` reports done, whichever comes first -
 * lets a real buzzer confirmation during a test step still register.
 *
 * @param ms Maximum time to keep ticking, in milliseconds.
 * @param settled Optional predicate; if non-null and it returns true, pumping stops early.
 * @returns void.
 */
static void pump(unsigned long ms, bool (*settled)() = nullptr) {     // runs the same tick functions the main loop() runs, for up to `ms` milliseconds or until `settled` reports done, whichever comes first
    unsigned long start      = millis();                                // reference time for the overall timeout
    unsigned long lastBuzzMs = start;                                  // last time the buzzer was sampled, for its own tick interval
    while (millis() - start < ms) {                                    // keep pumping until the timeout elapses
        unsigned long now = millis();                                   // current time for this iteration
        if (now - lastBuzzMs >= BUZZER_SAMPLE_MS) { lastBuzzMs = now; BUZZ::tickBuzzer(); } // sample the buzzer at its normal interval
        MODE::tickPinRelease();                                         // release the MODE pin on schedule, same as the main loop
        MODE::tickModeTimeout();                                        // detect a mode-press confirmation timeout, same as the main loop
        PARFUM::tickParfum();                                           // check the parfum timer for expiry, same as the main loop
        STRIP::tickStripEffect();                                       // advance animated-effect frames, same as the main loop
        STRIP::tickStripFade();                                         // fade LED colours toward targets, same as the main loop
        STRIP::tickStripOowChase();                                     // drive the out-of-water chase, same as the main loop
        STRIP::tickStripParfumBreathe();                                // drive the parfum breathe cue, same as the main loop
        ArduinoOTA.handle();                                             // keep OTA responsive even during a long self-test run
        if (settled && settled()) return;                              // the caller's completion predicate is satisfied - stop early
        delay(1);                                                        // brief yield between iterations
    }
}

/**
 * Runs one console-command test step: logs the step, dispatches the
 * command through the normal Telnet handler, then pumps ticks until
 * settled or the settle timeout elapses.
 *
 * @param label Human-readable description of this test step.
 * @param cmd Console command text to dispatch (as if typed over Telnet/Serial).
 * @param settleMs Maximum time to pump ticks waiting for the step to settle.
 * @param settled Optional predicate to end pumping early once satisfied.
 * @returns void.
 */
static void step(const char *label, const char *cmd, unsigned long settleMs, bool (*settled)() = nullptr) { // runs one console-command test step
    LOG::dbgPrintf("\n[TEST] %-30s console \"%s\"\n", label, cmd);   // announce this test step and the command it dispatches
    TELNET::handleCmd(cmd);                                           // dispatch the command through the normal console handler
    pump(settleMs, settled);                                            // pump ticks until settled or the timeout elapses
}

/** Same dispatch path a real UDP frame hits - see PROTOLINK::dispatchForTest(). */
/**
 * Runs one Link A opcode test step: logs the step, dispatches the opcode
 * through the same path a real UDP frame would hit, then pumps ticks until
 * settled or the settle timeout elapses.
 *
 * @param label Human-readable description of this test step.
 * @param opcode Link A opcode to dispatch.
 * @param payload Raw payload bytes for this opcode (may be null if `len` is 0).
 * @param len Payload length in bytes.
 * @param settleMs Maximum time to pump ticks waiting for the step to settle.
 * @param settled Optional predicate to end pumping early once satisfied.
 * @returns void.
 */
static void stepOpcode(const char *label, uint8_t opcode, const uint8_t *payload, size_t len, // runs one Link A opcode test step
                        unsigned long settleMs, bool (*settled)() = nullptr) {
    LOG::dbgPrintf("\n[TEST] %-30s opcode 0x%02X\n", label, opcode); // announce this test step and the opcode it dispatches
    PROTOLINK::dispatchForTest(opcode, payload, len);                 // dispatch through the same path a real UDP frame would hit
    pump(settleMs, settled);                                            // pump ticks until settled or the timeout elapses
}

/**
 * Runs the full self-test sweep: every console command and Link A opcode,
 * in sequence, verifying rejection paths and physically driving the
 * diffuser through its mode sweep.
 *
 * @returns void.
 */
void runSelfTest() {                                                  // runs the full self-test sweep
    const unsigned long MODE_CEIL_MS = MODE_CONFIRM_MS * MODE_MAX + 1000UL; // generous ceiling covering a full worst-case mode-press chain

    LOG::dbgPrintln("\n════════════════════════════════════════════════"); // opening banner
    LOG::dbgPrintln("  SELF-TEST - sweeping every command (WiFi/OTA excluded)"); // describe the test scope
    LOG::dbgPrintln("  A \"TIMED OUT\" line under a mode step is expected"); // set expectations for a bench test with no diffuser attached
    LOG::dbgPrintln("  if no diffuser is wired to MODE_PIN/BUZZER_PIN yet."); // explain what a run without hardware shows
    LOG::dbgPrintln("════════════════════════════════════════════════"); // closing banner rule

    step("quick status",               "S",        300);               // exercise the quick-status console command
    step("debug dump",                 "D",        300);               // exercise the full debug-dump console command

    step("effect cycle",               "E",        500);               // exercise the effect-cycle command (1st press)
    step("effect cycle",               "E",        500);               // exercise the effect-cycle command (2nd press)
    step("effect cycle",               "E",        500);               // exercise the effect-cycle command (3rd press)

    step("solid colour (red)",         "CFF0000",  500);               // exercise a manual solid-colour command (red)
    step("solid colour (green)",       "C00FF00",  500);               // exercise a manual solid-colour command (green)
    step("solid colour (blue)",        "C0000FF",  500);               // exercise a manual solid-colour command (blue)
    step("bad colour - reject",        "CGG0000",  300);               // exercise the malformed-colour rejection path

    step("parfum start (1 min)",       "P1",       1500);              // exercise starting a short parfum window
    step("parfum cancel",              "P0",       500);               // exercise cancelling an active parfum window
    step("bad parfum minutes - reject","P9999",    300);               // exercise the out-of-range parfum-duration rejection path

    LOG::dbgPrintln("\n[TEST] -- mode sweep (physically drives the diffuser) --"); // banner before the physical mode sweep
    step("mode -> CONT",               "M1", MODE_CEIL_MS, modeSettled); // drive to mode 1 (CONT) and wait for settling
    step("mode -> 10 SEC",             "M2", MODE_CEIL_MS, modeSettled); // drive to mode 2 (10 SEC) and wait for settling
    step("mode -> 2H AFTER SLEEP",     "M3", MODE_CEIL_MS, modeSettled); // drive to mode 3 (2H AFTER SLEEP) and wait for settling
    step("mode -> 4H AFTER SLEEP",     "M4", MODE_CEIL_MS, modeSettled); // drive to mode 4 (4H AFTER SLEEP) and wait for settling
    step("mode -> shutdown",           "M0", MODE_CEIL_MS, modeSettled); // drive to shutdown and wait for settling

    step("unknown command - reject",   "X",        300);               // exercise the unrecognized-command rejection path

    LOG::dbgPrintln("\n[TEST] -- Link A opcode equivalents (same PROTOLINK dispatch a real UDP frame hits) --"); // banner before the opcode-level sweep
    stepOpcode("status query",         (uint8_t)Proto::Opcode::DIFFUSER_STATUS_QUERY, (const uint8_t[]){1}, 1, 300); // exercise a non-silent status query
    stepOpcode("status poll (silent)", (uint8_t)Proto::Opcode::DIFFUSER_STATUS_QUERY, (const uint8_t[]){0}, 1, 300); // exercise a silent status poll
    stepOpcode("refill history",       (uint8_t)Proto::Opcode::DIFFUSER_HISTORY_QUERY, nullptr, 0, 300); // exercise the refill-history query
    stepOpcode("manual refill",        (uint8_t)Proto::Opcode::DIFFUSER_MANUAL_REFILL, nullptr, 0, 300); // exercise the manual-refill opcode
    {
        const uint8_t badTurnOn[] = { 9, 0, 0xFF, 0, 0, 40, 9, 0x1A };  // bad mode (9) - reject
        stepOpcode("turn-on, bad mode - reject", (uint8_t)Proto::Opcode::DIFFUSER_TURN_ON, badTurnOn, sizeof(badTurnOn), 300); // exercise the invalid-mode rejection path
    }
    {
        const uint8_t turnOn[] = { 1, 0, 0xFF, 0, 0, 255, 0, 0x1A };  // CONT, solid red
        stepOpcode("turn-on, valid (CONT, red)", (uint8_t)Proto::Opcode::DIFFUSER_TURN_ON, turnOn, sizeof(turnOn), MODE_CEIL_MS, modeSettled); // exercise a valid turn-on request end to end
    }
    {
        const uint8_t parfumBad[] = { 0, 1, 0 };   // 1 minute, mode 0 - invalid mode
        stepOpcode("parfum, bad mode - reject", (uint8_t)Proto::Opcode::DIFFUSER_PARFUM_START, parfumBad, sizeof(parfumBad), 300); // exercise the invalid-mode parfum rejection path
    }
    {
        const uint8_t parfumOk[] = { 0, 1, 1 };    // 1 minute, mode 1 (CONT)
        stepOpcode("parfum start (1 min, CONT)", (uint8_t)Proto::Opcode::DIFFUSER_PARFUM_START, parfumOk, sizeof(parfumOk), 1000); // exercise a valid parfum-start opcode
    }
    stepOpcode("parfum cancel",        (uint8_t)Proto::Opcode::DIFFUSER_PARFUM_CANCEL, nullptr, 0, 500); // exercise the parfum-cancel opcode
    stepOpcode("shutdown",             (uint8_t)Proto::Opcode::DIFFUSER_SHUTDOWN, nullptr, 0, MODE_CEIL_MS, modeSettled); // exercise the shutdown opcode end to end
    stepOpcode("unrecognized opcode - reject", 0x7F, nullptr, 0, 300); // exercise the unrecognized-opcode rejection path

    LOG::dbgPrintln("\n════════════════════════════════════════════════"); // closing banner
    LOG::dbgPrintln("  SELF-TEST COMPLETE");                          // announce the completed run
    LOG::dbgPrintln("════════════════════════════════════════════════\n"); // closing banner rule
}

} // namespace TEST
#endif // DIF_TEST_MODE
