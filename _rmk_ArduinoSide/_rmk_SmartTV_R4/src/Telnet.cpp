/**
 * File:        Telnet.cpp
 * Description: SmartTV's own remote Telnet debug console (single-slot,
 *              same policy as the Diffuser's Telnet). Owns the
 *              WiFiServer lifecycle, the single-client accept/evict
 *              loop, its own liveness ping/pong protocol, and the
 *              Mirror() sink Debug::print() feeds every Serial line
 *              through. Enable state is app-controlled (SET_TELNET_ENABLE,
 *              see AppLink.cpp) and never persisted - resets to OFF on
 *              every reboot.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Telnet.h"                                                  // this file's own declarations
#include "Globals.h"                                                 // TELNET_PORT, TELNET::State
// APP::sendWelcomeBanner()/termMsgLog() for the client-accept banner/trace
// below. This client-accept branch is UNRELIABLE on this board, not
// simply "never fires" as an earlier version of this comment claimed:
// live-tested repeatedly (direct TCP connect + a UDP-triggered
// termMsgLog() line that should arrive on the Telnet socket) - one
// attempt got the line through cleanly, four immediately following
// attempts (same board, same session, nothing else changed) got nothing
// at all, TCP connect always reporting success regardless. WiFiS3's
// WiFiServer::available() genuinely seems to recognize a pending client
// only sometimes here. Root cause is inside the WiFiS3 library, not this
// code; not chased further since the UDP/MQTT LOG frame termMsgLog()
// always sends (see AppLink.cpp) and already covers live diagnostics
// without depending on this working. Left wired since it clearly CAN
// work - useful if a future WiFiS3 update makes it reliable.
#include "AppLink.h"                                                 // APP::sendWelcomeBanner(), APP::termMsgLog

namespace TELNET {                                                   // SmartTV's own remote Telnet console namespace

// The two sockets take about 2 KB of memory for their receive buffers, and
// the console is almost never used. So they are made when it is switched on
// for the first time, and kept from then on.
static WiFiServer *g_srv = nullptr;                                   // server socket, listening on TELNET_PORT
static WiFiClient *g_cli = nullptr;                                   // the single connected client, if any; made together with g_srv

static uint32_t s_lastPingMs = 0;                                    // timestamp of the last liveness ping sent
static uint32_t s_lastPongMs = 0;                                    // timestamp of the last liveness pong received
static bool s_wasClientUp = false;                                   // last-seen client-connected state, for edge detection

/**
 * Makes the sockets and starts listening on TELNET_PORT, if that has not
 * been done yet.
 *
 * @returns void — starts the Telnet server as a side effect.
 */
static void openSockets() {                                           // makes the sockets, once
    if (!g_srv) {                                                     // first use since the start
        g_cli = new WiFiClient();                                     // no client yet
        g_srv = new WiFiServer(TELNET_PORT);                          // the listening side
    }
    g_srv->begin();                                                   // start listening, does nothing if it already does
}

/**
 * Sends the liveness ping on LIVENESS_PING_MS while a client looks
 * connected, and drains incoming bytes looking for the pong. A fresh
 * connection gets the same optimistic grace period as Debug.cpp's Serial
 * version - see its comment.
 *
 * @returns void — services the client liveness ping/pong protocol as a side effect.
 */
static void livenessTick() {                                         // services the connected client's liveness ping/pong protocol
    bool isUp = IsClientConnected();                                   // current client-connected state
    if (isUp && !s_wasClientUp) {                                      // fresh connection edge
        s_lastPongMs = millis();                                        // optimistic grace - assume alive right away
        s_lastPingMs = 0;                                               // force an immediate ping this tick
    }
    s_wasClientUp = isUp;                                               // remember this tick's state for the next edge check
    if (!isUp) return;                                                  // nothing to do without a connected client

    uint32_t now = millis();                                            // current timestamp
    if ((uint32_t)(now - s_lastPingMs) >= LIVENESS_PING_MS) {           // due for another ping
        DLOGV_TELNET("liveness ping sent");                             // verbose log of the ping
        g_cli->write((uint8_t)LIVENESS_PING_BYTE);                     // send the ping byte
        s_lastPingMs = now;                                              // record this ping's timestamp
    }
    while (g_cli->available() > 0) {                                   // drain every waiting byte
        if (g_cli->read() == LIVENESS_PONG_BYTE) {                     // a pong arrived
            DLOGV_TELNET("liveness pong received");                     // verbose log of the pong
            s_lastPongMs = now;                                          // refresh the liveness timestamp
        }
    }
}

/**
 * Accepts a new client (evicting whatever was connected before - single
 * slot, same policy as the Diffuser's Telnet) and drops a dead one.
 * Call every loop() iteration.
 *
 * @returns void — accepts/evicts clients and services liveness as a side effect.
 */
void Loop() {                                                         // accepts/evicts the single Telnet client, services liveness
    if (!TELNET::State.Enabled) {                                      // mirroring is currently disabled
        if (g_cli && g_cli->connected()) g_cli->stop();                // drop any lingering client
        return;                                                         // nothing more to do while disabled
    }

    // WiFiS3's WiFiServer has no hasClient() (unlike ESP8266/ESP32) -
    // available() itself is both the "is one waiting" check and the accept
    // step; it returns an unconnected WiFiClient when nothing's pending.
    WiFiClient incoming = g_srv->available();                          // check for (and accept) a pending client
    if (incoming) {                                                     // a new client is waiting
        if (g_cli->connected()) g_cli->stop();                         // evict whatever was connected before - single slot
        *g_cli = incoming;                                              // adopt the new client
        APP::termMsgLog(APP_LOG_WRN, APP_SRC_SYS, "APP", "Telnet::Loop", "client accepted, connected=[%d]", (int)g_cli->connected()); // log the accept (see class doc on its unreliability)
        APP::sendWelcomeBanner("TELNET");                               // send the welcome banner to the new client
    }

    livenessTick();                                                     // service the ping/pong protocol every tick
}

/**
 * Enables or disables Telnet mirroring, stopping the client if disabling.
 *
 * @param on New enabled state.
 * @returns void — toggles mirroring and may stop the client as a side effect.
 */
void SetEnabled(bool on) {                                           // enables/disables Telnet mirroring
    DLOG_TELNET("enabled [%d] -> [%d]", (int)TELNET::State.Enabled, (int)on); // log the state transition
    TELNET::State.Enabled = on;                                        // commit the new state
    if (on) openSockets();                                             // ready for a client
    else if (g_cli && g_cli->connected()) g_cli->stop();               // drop the client immediately if disabling
}

/**
 * Reports whether Telnet mirroring is currently enabled.
 *
 * @returns Whether Telnet mirroring is enabled.
 */
bool IsEnabled() {                                                    // reports whether Telnet mirroring is enabled
    return TELNET::State.Enabled;                                      // current cached state
}

/**
 * Reports whether a client is currently connected while mirroring is enabled.
 *
 * @returns true if enabled and the socket reports a connected client.
 */
bool IsClientConnected() {                                            // reports whether a client is currently connected
    return TELNET::State.Enabled && g_cli && *g_cli && g_cli->connected(); // enabled AND a real, connected client socket
}

/**
 * Reports whether the connected client has answered a liveness ping recently.
 *
 * @returns Connected AND liveness pong received recently.
 */
bool IsClientResponsive() {                                          // reports whether the client is connected AND genuinely live
    if (!IsClientConnected()) return false;                            // not even connected
    return (uint32_t)(millis() - s_lastPongMs) < LIVENESS_TIMEOUT_MS; // true only if a pong arrived recently enough
}

/**
 * Sets the Telnet mirror verbosity level.
 *
 * @param level New verbosity level.
 * @returns void — updates the verbosity level as a side effect.
 */
void SetVerbosity(uint8_t level) {                                   // sets the Telnet mirror verbosity level
    TELNET::State.Verbosity = level;                                   // commit the new level
}

/**
 * Returns the current Telnet mirror verbosity level.
 *
 * @returns Current Telnet verbosity level.
 */
uint8_t Verbosity() {                                                 // returns the current Telnet mirror verbosity level
    return TELNET::State.Verbosity;                                    // current cached level
}

/**
 * Mirrors one line to the connected client - no-op while disabled or no
 * client is attached. Called by Debug::print().
 *
 * @param line The line to mirror (no newline appended).
 * @returns void — writes to the connected client as a side effect.
 */
void Mirror(const char *line) {                                      // mirrors one line to the connected Telnet client
    // NOTE: deliberately no DLOG*_TELNET() call anywhere in this function -
    // termMsgLog() (AppLink.cpp) calls Mirror() to reach the Telnet client,
    // so any DLOG*_TELNET() call here would feed straight back into
    // termMsgLog() -> Mirror() again the instant DBG_TELNET(_V) is on and
    // SET_TELNET_VERBOSITY is raised to match - infinite recursion.
    if (!IsClientResponsive()) return;                                 // no-op while disabled/unconnected/unresponsive
    g_cli->print(line);                                              // write the line to the client socket
}

/**
 * DIAG_HEALTH CAT_TELNET - logs this module's full state: config and
 * live console/client state.
 *
 * @returns void — logs the TELNET diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "TELNET", __func__, "==== TELNET  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "TELNET", __func__, "Port [%d] liveness ping [%lu] ms timeout [%lu] ms", // report port, liveness ping, timeout
        TELNET_PORT, (unsigned long)LIVENESS_PING_MS, (unsigned long)LIVENESS_TIMEOUT_MS);

    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "TELNET", __func__, "==== TELNET  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "TELNET", __func__, "Enabled [%s] verbosity [%d]", TELNET::State.Enabled ? "ON" : "OFF", TELNET::State.Verbosity); // report enabled, verbosity
    APP::termMsgLog(APP_LOG_INF, APP_SRC_SYS, "TELNET", __func__, "Client connected [%s] responsive [%s]", // report client connected, responsive
        IsClientConnected() ? "yes" : "no", IsClientResponsive() ? "yes" : "no");
}

} // namespace TELNET
