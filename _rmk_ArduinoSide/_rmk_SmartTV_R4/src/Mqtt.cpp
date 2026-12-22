/**
 * File:        Mqtt.cpp
 * Description: HiveMQ cloud transport (MQTT over TLS). Owns the
 *              PubSubClient lifecycle (Setup/Loop/Reconnect), builds the
 *              device-scoped c2d/d2c topic strings, stages incoming
 *              broker payloads for the shared binary frame dispatcher,
 *              and publishes outgoing frames on the d2c topic. Ported
 *              1:1 from _FuZzAPP_SmartTV_R4.ino's MQTT namespace.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Mqtt.h"                                                    // this file's own declarations
#include "Globals.h"                                                 // MQTT_Cli, MQTT_Net, MQTT::State, TimeNow, APP::State
#include "Net.h"                                                     // NET::DeviceId(), NET::Connected_Cached()
#include "Udpraw.h"                                                  // UDPRAW::State.Status (ambilight guard)
#include "AppLink.h"                                                 // APP::dispatchFrame, APP::termMsgLog
#include "MqttCred.h"                                                // MQTTCRED::State (provisioned credentials)
#include "Debug.h"                                                   // DLOGV_MQTT macro
#include <string.h>                                                  // memcpy
#include <stdio.h>                                                   // snprintf

namespace MQTT {                                                     // HiveMQ cloud transport namespace

static void Dispatch();                                              // forward declaration, defined below

static char g_topicC2D[6 + MQTT_DEVICE_ID_MAX + 8];                  // controller-to-device topic string, lazily built
static char g_topicD2C[6 + MQTT_DEVICE_ID_MAX + 8];                  // device-to-controller topic string, lazily built
static bool g_topicsBuilt = false;                                   // true once both topic strings have been built
static uint32_t g_lastMqttPump = 0;                                   // timestamp of the last real MQTT_Cli.loop() call
static uint32_t g_lastMqttPoll = 0;                                   // timestamp of the last look at the link, limits the modem traffic

/**
 * Lazily builds the device-scoped c2d/d2c topic strings from the
 * board's device id. Idempotent - only builds once per boot.
 *
 * @returns void — builds g_topicC2D/g_topicD2C as a side effect.
 */
static void buildTopics() {                                          // lazily builds the c2d/d2c topic strings, once
    if (g_topicsBuilt) return;                                        // already built this boot
    snprintf(g_topicC2D, sizeof(g_topicC2D), "%s%s%s", MQTT_TOPIC_BASE, NET::DeviceId(), MQTT_TOPIC_C2D_SUFFIX); // build the controller-to-device topic
    snprintf(g_topicD2C, sizeof(g_topicD2C), "%s%s%s", MQTT_TOPIC_BASE, NET::DeviceId(), MQTT_TOPIC_D2C_SUFFIX); // build the device-to-controller topic
    g_topicsBuilt = true;                                             // mark as built
}

/**
 * One-time client config + first connect. Call once from setup(). Both
 * the TCP+TLS handshake and PubSubClient's own CONNACK wait are capped
 * (4s each) - both default to effectively-unbounded blocking on this
 * board otherwise, and Reconnect() calls them synchronously from loop(),
 * which would freeze LED refresh/lux sampling/TV detection for an
 * unbounded stretch while the broker is unreachable.
 *
 * @returns void — configures the MQTT client and attempts a first connect as a side effect.
 */
void Setup() {                                                        // one-time MQTT client config + first connect
    buildTopics();                                                     // ensure the topic strings exist

    MQTT_Cli.setServer(MQTT_HOST, MQTT_PORT);                          // configure the broker host/port
    MQTT_Cli.setCallback(Callback);                                    // register the RX callback
    MQTT_Cli.setBufferSize(MQTT_BUF_SIZE);                             // set the client's packet buffer size
    MQTT_Cli.setKeepAlive(MQTT_KEEPALIVE);                             // set the MQTT keepalive interval

    MQTT_Net.setConnectionTimeout(4000);                               // cap the TCP+TLS handshake at 4s
    MQTT_Cli.setSocketTimeout(4);                                      // cap PubSubClient's own CONNACK wait at 4s

    if (NET::IsConnected()) Reconnect();                               // attempt an immediate first connect if WiFi is already up
}

/**
 * Services the broker each loop(): reconnects if down, else pumps the
 * client + dispatches any staged command every 30ms (keepalive is 10s,
 * huge slack). Self-heals on WiFi regain via the shared NET cache - no
 * hook needed in NET::Check().
 *
 * @returns void — services the MQTT client and dispatches staged frames as a side effect.
 */
void Loop() {                                                         // services the MQTT client every board loop() tick
    if (TimeNow - g_lastMqttPoll < 30) return;                        // connected() is a serial round trip to the WiFi chip - never ask on every loop() pass
    g_lastMqttPoll = TimeNow;                                         // remember when this look happened
    if (!NET::Connected_Cached()) { MQTT::State.Up = false; return; } // no WiFi means no broker
    if (!MQTT_Cli.connected()) { MQTT::State.Up = false; Reconnect(); return; } // not connected to the broker - attempt reconnect

    MQTT::State.Up = true;                                              // socket still open - re-assert Up (Publish() may have cleared it during an ambilight stream)

    MQTT_Cli.loop();                                                  // keepalive and inbound packets, may stage one frame via Callback()
    Dispatch();                                                       // run the staged frame, if any
    g_lastMqttPump = TimeNow;                                         // the session was serviced now
}

/**
 * Broker RX callback - stages the raw frame bytes for Dispatch() to run
 * after MQTT_Cli.loop() returns (publishing from inside this callback is
 * unsafe). Only ever fires for the c2d topic (this board never publishes
 * there), so unlike the original there's no self-echo to filter and no
 * sender-tag byte to strip - the topic split removes that whole problem.
 *
 * @param topic  MQTT topic the message arrived on (unused, always c2d).
 * @param payload Raw message bytes.
 * @param length  Byte length of payload.
 * @returns void — stages the frame for later dispatch as a side effect.
 */
void Callback(char* topic, byte* payload, unsigned int length) {     // stages an incoming broker payload for later dispatch
    (void)topic;                                                       // unused parameter, silence the warning
    if (length < 1) return;                                            // nothing to stage
    DLOGV_MQTT("rx [%d] bytes on [%s]%s", length, topic, MQTT::State.RxPending ? " (dropped, previous still pending)" : ""); // verbose log of the receive
    if (MQTT::State.RxPending) return;                                 // previous staged frame not yet dispatched - drop this one
    unsigned int n = length;                                           // clamped byte count to copy
    if (n >= APP_UDP_MAX_BUFFER_SIZE) n = APP_UDP_MAX_BUFFER_SIZE - 1; // clamp to the shared receive buffer's capacity
    memcpy(APP::State.RecvBuff, payload, n);                           // copy the payload into the shared receive buffer
    MQTT::State.RxLen     = (int)n;                                    // record the staged frame's length
    MQTT::State.RxPending = true;                                      // mark a frame as staged for Dispatch()
}

/**
 * Runs a staged frame through the same binary dispatcher UDP uses
 * (APP::dispatchFrame) - both transports carry identical v1 frame
 * bytes (01_PROTOCOL.md SS5), so no ASCII newline-stripping or
 * null-termination is needed here unlike the original.
 *
 * @returns void — dispatches the staged frame as a side effect.
 */
static void Dispatch() {                                             // dispatches the staged frame through the shared frame parser
    if (!MQTT::State.RxPending) return;                                // nothing staged
    int len = MQTT::State.RxLen;                                       // the staged frame's length
    MQTT::State.RxPending = false;                                     // consume the staged flag before dispatching


    APP::dispatchFrame((const uint8_t*)APP::State.RecvBuff, len, APP_TRANSPORT_MQTT); // route the frame through the shared dispatcher
}

/**
 * Publishes a raw v1 frame on the d2c topic (device -> controller). No
 * sender-tag byte needed - this board never subscribes to d2c, so there's
 * no echo to distinguish.
 *
 * Ambilight guard: the .ino skips MQTT::Loop() for the whole time an
 * ambilight stream is active, so no keepalive PINGREQ goes out and the
 * broker drops the session ~1.5x MQTT_KEEPALIVE later - but nothing
 * cleared State.Up, so frames kept being written into a dead TLS socket
 * mid-stream. Once a full keepalive interval has passed without a pump
 * while streaming, the session can no longer be trusted: mark it down and
 * stop publishing. Frames sent in the first seconds of a stream (e.g. the
 * "Ambilight ON" status edge) still go out. Loop() re-asserts Up (or
 * reconnects) as soon as the stream ends.
 *
 * @param buf Frame bytes to publish.
 * @param len Byte length of buf.
 * @returns void — publishes the frame as a side effect.
 */
void Publish(const uint8_t* buf, size_t len) {                       // publishes a raw v1 frame on the d2c topic
    if (MQTT::State.Up && UDPRAW::State.Status
            && (TimeNow - g_lastMqttPump) >= (uint32_t)MQTT_KEEPALIVE * 1000UL) { // streaming and unpumped for a full keepalive - broker has (or is about to) drop us
        MQTT::State.Up = false;                                         // stop trusting the stale session
        DLOGV_MQTT("publish suspended: ambilight streaming, no pump for [%lu] ms", (unsigned long)(TimeNow - g_lastMqttPump)); // verbose log of the suspend
    }
    if (!MQTT::State.Up || buf == NULL || len == 0) return;            // not connected, or nothing to publish
    buildTopics();                                                     // ensure the topic strings exist
    DLOGV_MQTT("tx [%d] bytes on [%s]", (int)len, g_topicD2C);        // verbose log of the publish
    NET::SetModemWait(MODEM_TIMEOUT);                                 // a TLS write may be slow on a weak link
    MQTT_Cli.beginPublish(g_topicD2C, len, false);                    // start the publish (non-retained)
    MQTT_Cli.write(buf, len);                                          // write the frame bytes
    MQTT_Cli.endPublish();                                             // finish the publish
    NET::SetModemWait(NET_MODEM_WAIT_MS);                             // back to the short limit
}

/**
 * Returns (building if needed) the c2d topic string.
 *
 * @returns The c2d topic string.
 */
const char* Topic_C2D() {                                            // returns (building if needed) the c2d topic string
    buildTopics();                                                     // ensure the topic strings exist
    return g_topicC2D;                                                 // the built topic string
}

/**
 * Throttled (re)connect. Client id carries APP::State.SessionId so a
 * reboot presents a fresh id and HiveMQ never kicks us for a duplicate.
 * On success, subscribes the c2d topic. Deferred entirely while an
 * ambilight stream is active or the TV on/off transition is mid-flight -
 * a stall here (the connect() call is a blocking TLS handshake of
 * unbounded duration) would otherwise freeze that ramp for 1-2+ seconds.
 * Skipped before touching LastTry so the very next attempt isn't held
 * back by an extra throttle wait it never used. Does nothing if no
 * credentials have ever been provisioned (MqttCred::State.valid).
 * Backs the retry interval off after MQTT_BACKOFF_STREAK consecutive
 * failures (e.g. a persistently rejected credential) - each attempt is
 * still a blocking call of unbounded duration, so a tight failure loop
 * burns disproportionately more of loop()'s time than a healthy one ever
 * would; spacing failed attempts out further keeps that bounded without
 * touching the per-attempt call itself.
 *
 * @returns void — attempts a throttled/backoff reconnect as a side effect.
 */
void Reconnect() {                                                    // throttled/backoff broker (re)connect
    if (UDPRAW::State.Status || TV::State.Transitioning) return;       // deferred while ambilight streams or a TV transition is mid-flight
    if (!MQTTCRED::State.valid) return;                                 // no credentials provisioned yet
    uint32_t retryMs = (MQTT::State.FailStreak >= MQTT_BACKOFF_STREAK) ? MQTT_BACKOFF_RETRY_MS : MQTT_RETRY_MS; // back off after a failure streak
    if (TimeNow - MQTT::State.LastTry < retryMs) return;               // still within the retry throttle window
    MQTT::State.LastTry = TimeNow;                                      // record this attempt's timestamp

    buildTopics();                                                     // ensure the topic strings exist

    char cid[32];                                                       // client id buffer
    snprintf(cid, sizeof(cid), "SmartTV-R4-%s", NET::DeviceId());      // build a device-scoped client id

    NET::SetModemWait(MODEM_TIMEOUT);                                 // the TLS handshake may take several seconds
    bool ok = MQTT_Cli.connect(cid, MQTTCRED::State.user, MQTTCRED::State.pass); // attempt the blocking connect
    NET::SetModemWait(NET_MODEM_WAIT_MS);                             // back to the short limit
    if (ok) {                                                           // connect succeeded
        MQTT::State.Up = true;                                          // mark the session as up
        MQTT::State.FailStreak = 0;                                     // reset the failure streak
        MQTT_Cli.subscribe(g_topicC2D);                                 // subscribe to the controller-to-device topic
        APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "APP", "MQTT::Reconnect", "connected, cid=[%s] sub=[%s]", cid, g_topicC2D); // log success
    } else {                                                            // connect failed
        MQTT::State.Up = false;                                         // mark the session as down
        if (MQTT::State.FailStreak < 255) MQTT::State.FailStreak++;    // increment the failure streak, capped
        // PubSubClient::state() codes: -4 TIMEOUT, -3 CONNECTION_LOST,
        // -2 CONNECT_FAILED, -1 DISCONNECTED, 1 BAD_PROTOCOL,
        // 2 BAD_CLIENT_ID, 3 UNAVAILABLE, 4 BAD_CREDENTIALS, 5 UNAUTHORIZED.
        APP::termMsgLog(APP_LOG_WRN, APP_SRC_SYS, "APP", "MQTT::Reconnect", "connect FAILED state=[%d] streak=[%d] cid=[%s] user=[%s]", MQTT_Cli.state(), MQTT::State.FailStreak, cid, MQTTCRED::State.user); // log the failure
    }
}

/**
 * DIAG_HEALTH CAT_MQTT - logs this module's full state: broker config
 * (topics only - credentials live in MqttCred, see MQTTCRED::Debug())
 * and live connection state.
 *
 * @returns void — logs the MQTT diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "==== MQTT  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Host [%s] port [%d]", MQTT_HOST, MQTT_PORT); // report host, port
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Topic base [%s] c2d [%s] d2c [%s]", MQTT_TOPIC_BASE, MQTT_TOPIC_C2D_SUFFIX, MQTT_TOPIC_D2C_SUFFIX); // report topic base, c2d, d2c
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Keepalive [%d] s retry [%d] ms backoff after [%d] streak, then [%d] ms", // report keepalive, retry, backoff after, streak then
        MQTT_KEEPALIVE, MQTT_RETRY_MS, MQTT_BACKOFF_STREAK, MQTT_BACKOFF_RETRY_MS);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Device id [%s]", NET::DeviceId()); // report device id

    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "==== MQTT  state ===="); // section header
    APP::termMsgLog(MQTT_Cli.connected() ? APP_LOG_INF : APP_LOG_ERR, APP_SRC_SYS, "MQTT", __func__, "Client [%s]", MQTT_Cli.connected() ? "ON" : "OFF"); // report client
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Cached up [%s] fail streak [%d]", MQTT::State.Up ? "ON" : "OFF", MQTT::State.FailStreak); // report cached up, fail streak
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Last (re)connect [%lu] ms ago", TimeNow - MQTT::State.LastTry); // report last (re)connect
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "MQTT", __func__, "Rx pending [%s] rx len [%d]", MQTT::State.RxPending ? "ON" : "OFF", MQTT::State.RxLen); // report rx pending, rx len
}

} // namespace MQTT
