/**
 * File:        MqttCred.cpp
 * Description: MQTT broker credential provisioning. Owns the EEPROM-
 *              persisted username/password pair (State.user/State.pass),
 *              loading it at boot (Load()) and live-verifying + saving a
 *              new candidate pair against the real broker before ever
 *              trusting it (SetCredentials()) - the app-facing handler
 *              for the SET_MQTT_CREDENTIALS opcode.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "MqttCred.h"                                                // this file's own declarations
#include "Globals.h"                                                 // MQTT_Cli, MQTT::State, State, TimeNow
#include "Eeprom.h"                                                  // EE::w()
#include "Net.h"                                                     // NET::DeviceId()
#include "Mqtt.h"                                                    // MQTT::Topic_C2D()
#include "AppLink.h"                                                 // Proto::AckResult
#include "Debug.h"                                                   // DLOG_MQTTCRED/DLOGV_MQTTCRED macros
#include <EEPROM.h>                                                  // EEPROM.length()/read()
#include <string.h>                                                  // strcmp, strncpy
#include <stdio.h>                                                   // snprintf

namespace MQTTCRED {                                                 // MQTT credential provisioning namespace

/**
 * Computes the first EEPROM address of the credential block - the
 * opposite end of the region from the settings array at
 * EE_START_READ_INDEX (see MQTTCRED_BLOCK_SIZE's layout comment in
 * Globals.h).
 *
 * @returns The credential block's base EEPROM address.
 */
static int EEBase() {                                                // computes the credential block's base EEPROM address
    return EEPROM.length() - MQTTCRED_BLOCK_SIZE;                     // anchored at the opposite end from the settings array
}

/**
 * Persists State.user/State.pass to their EEPROM anchor, byte-verified.
 * Only called after a live broker verify has already succeeded (see
 * SetCredentials()) and only when the pair actually differs from what's
 * cached, so an unchanged resend never wears EEPROM for nothing.
 *
 * @returns void — writes the credential pair to EEPROM as a side effect.
 */
static void Save() {                                                 // persists the credential pair to EEPROM, byte-verified
    int base = EEBase();                                              // the credential block's base address
    EE::w(base, MQTTCRED_MAGIC);                                      // write the validity marker byte
    int p = base + 1;                                                 // write cursor, just past the magic byte
    for (int i = 0; i < MQTTCRED_USER_MAX + 1; i++) EE::w(p + i, (uint8_t)State.user[i]); // write the username, including its NUL
    p += MQTTCRED_USER_MAX + 1;                                       // advance past the username field
    for (int i = 0; i < MQTTCRED_PASS_MAX + 1; i++) EE::w(p + i, (uint8_t)State.pass[i]); // write the password, including its NUL
}

/**
 * Loads cached credentials from EEPROM. Call once from setup(). Leaves
 * State.valid=false (and both strings empty) if the magic byte at
 * EEBase() doesn't match MQTTCRED_MAGIC - never configured, a fresh
 * board, or a still-blank/erased region. MQTT::Reconnect() checks
 * State.valid before ever touching MQTT_Cli.connect().
 *
 * @returns void — loads State.user/State.pass/State.valid as a side effect.
 */
void Load() {                                                        // loads cached credentials from EEPROM at boot
    int base = EEBase();                                              // the credential block's base address
    uint8_t magic = EEPROM.read(base);                                // the stored validity marker byte
    if (magic != MQTTCRED_MAGIC) {                                    // no valid credentials were ever saved
        DLOG_MQTTCRED("no cached credentials (magic mismatch at base [%d])", base); // log the miss
        State.valid   = false;                                         // mark as invalid
        State.user[0] = '\0';                                          // clear the username
        State.pass[0] = '\0';                                          // clear the password
        return;                                                        // nothing more to load
    }

    int p = base + 1;                                                 // read cursor, just past the magic byte
    for (int i = 0; i < MQTTCRED_USER_MAX + 1; i++) State.user[i] = (char)EEPROM.read(p + i); // read the username, including its NUL
    State.user[MQTTCRED_USER_MAX] = '\0';                             // force-terminate defensively
    p += MQTTCRED_USER_MAX + 1;                                       // advance past the username field
    for (int i = 0; i < MQTTCRED_PASS_MAX + 1; i++) State.pass[i] = (char)EEPROM.read(p + i); // read the password, including its NUL
    State.pass[MQTTCRED_PASS_MAX] = '\0';                             // force-terminate defensively

    State.valid = true;                                                // mark as valid, safe for MQTT::Reconnect() to use
}

/**
 * SET_MQTT_CREDENTIALS opcode handler. Verifies the candidate pair with a
 * real (blocking) connect() against the broker before trusting or
 * persisting anything - same blocking-TLS-handshake precedent as
 * MQTT::Reconnect(). On success the new pair is adopted immediately
 * (MQTT::State.Up=true, subscribed) and saved to EEPROM only if it
 * differs from what was already cached. On failure nothing is touched -
 * any previously-good cached pair is left alone, and the next throttled
 * MQTT::Reconnect() cycle quietly restores that old session.
 *
 * @param user Candidate MQTT username.
 * @param pass Candidate MQTT password.
 * @returns AckResult::OK (verified+adopted), REJECTED (empty user/pass),
 *          or UNAUTHORIZED (broker refused this pair).
 */
Proto::AckResult SetCredentials(const char* user, const char* pass) { // verifies + (on success) adopts a candidate credential pair
    if (!user || !pass || user[0] == '\0' || pass[0] == '\0') {       // reject an incomplete pair outright
        DLOG_MQTTCRED("rejected - empty user or pass");                // log the rejection
        return Proto::AckResult::REJECTED;                             // report rejected, no broker attempt made
    }
    DLOGV_MQTTCRED("verifying candidate pair, user=[%s]", user);       // verbose log of the verify attempt (never logs the password)

    // Force a clean connect attempt - if a session with the OLD (still-good)
    // credentials happens to be up, drop it first so the result below is
    // unambiguous (PubSubClient::connect() otherwise treats an already-open
    // socket inconsistently across states).
    if (MQTT_Cli.connected()) MQTT_Cli.disconnect();                  // drop any existing session first

    char cid[32];                                                      // client id buffer
    snprintf(cid, sizeof(cid), "SmartTV-R4-%s", NET::DeviceId());     // build a device-scoped client id
    bool ok = MQTT_Cli.connect(cid, user, pass);                      // attempt the blocking verify connect

    if (!ok) {                                                         // broker rejected this pair
        DLOG_MQTTCRED("broker rejected candidate pair, state=[%d]", MQTT_Cli.state()); // log the rejection
        MQTT::State.Up = false;                                        // mark the session as down
        // Deliberately not touching State.user/State.pass/EEPROM - a bad
        // candidate never overwrites a previously-good cached pair, and
        // MQTT::Reconnect() will quietly re-establish it on its own next tick.
        return Proto::AckResult::UNAUTHORIZED;                         // report unauthorized
    }
    DLOG_MQTTCRED("broker accepted candidate pair");                   // log the successful verify

    MQTT_Cli.subscribe(MQTT::Topic_C2D());                            // subscribe to the controller-to-device topic
    MQTT::State.Up      = true;                                       // mark the session as up
    MQTT::State.LastTry = TimeNow;                                     // record this as the latest connect attempt

    bool changed = !State.valid
        || strcmp(State.user, user) != 0
        || strcmp(State.pass, pass) != 0;                              // true if this pair differs from what's already cached

    strncpy(State.user, user, MQTTCRED_USER_MAX); State.user[MQTTCRED_USER_MAX] = '\0'; // adopt the new username, force-terminated
    strncpy(State.pass, pass, MQTTCRED_PASS_MAX); State.pass[MQTTCRED_PASS_MAX] = '\0'; // adopt the new password, force-terminated
    State.valid = true;                                                // mark as valid

    if (changed) Save();                                               // persist only if the pair actually changed

    return Proto::AckResult::OK;                                       // report verified + adopted
}

/**
 * DIAG_HEALTH CAT_MQTTCRED - logs this module's full state: config and
 * the currently-cached credential pair (username shown, password masked -
 * unlike WiFi's printed password, these are app-provisioned and rotate
 * independently of a physical device flash, so there's less reason to
 * expose them here).
 *
 * @returns void — logs the MQTTCRED diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTTCRED", __func__, "==== MQTTCRED  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTTCRED", __func__, "User max [%d] pass max [%d] block size [%d] bytes", // report user max, pass max, block size
        MQTTCRED_USER_MAX, MQTTCRED_PASS_MAX, MQTTCRED_BLOCK_SIZE);

    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTTCRED", __func__, "==== MQTTCRED  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTTCRED", __func__, "Valid [%s] user [%s] pass [%d chars]", // report valid, user, pass
        MQTTCRED::State.valid ? "yes" : "no", MQTTCRED::State.valid ? MQTTCRED::State.user : "(none)",
        MQTTCRED::State.valid ? (int)strlen(MQTTCRED::State.pass) : 0);
}

} // namespace MQTTCRED
