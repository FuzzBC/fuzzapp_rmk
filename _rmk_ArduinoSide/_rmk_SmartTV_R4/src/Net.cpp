/**
 * File:        Net.cpp
 * Description: WiFi + NTP/RTC network layer. Owns the WiFi connect/
 *              reconnect state machine (Setup/Connect/Check/Reconnect),
 *              the cached connectivity check other modules poll every
 *              loop, the fixed per-deployment MQTT device id, and the
 *              NTP-backed RTC (RTC_Begin/RTC_Parse/RTC_Resync/
 *              RTC_RetryTask) that keeps NET::Date.time[] current.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Net.h"                                                     // this file's own declarations
#include "Globals.h"                                                 // NET_WifiSt, NET::Wifi, NET::Date, RTC_TimeClient, TimeNow
#include "Udpraw.h"                                                  // UDPRAW::State.Status, UDPRAW::UdpSet()
#include "AppLink.h"                                                 // APP::UdpSet(), APP::termMsgLog
#include "DifLink.h"                                                 // DIF::UdpSet()
#include "Debug.h"                                                   // DLOG_NET/DLOGV_NET macros
#include <string.h>                                                  // strlen (Debug())

namespace NET {                                                       // WiFi and clock subsystem

static uint32_t g_lastBegin = 0;                                      // millis() timestamp of the last WiFi.begin() call
static int32_t  g_tzOffset = 0;                                       // seconds currently added to UTC, see applyTimezone()

/**
 * Sets how long the WiFi library waits for one answer of the WiFi chip.
 * The library (WiFiS3, Modem.cpp) skips a plain "ERROR" answer and keeps
 * waiting for a better one until its limit, 10 s by default, and the whole
 * sketch stands still meanwhile. That happened on the first contact after a
 * quiet period: the chip must look up the phone's address again (ARP), holds
 * only 3 packets until it knows it, and answers "ERROR" to the 4th.
 * Normal answers take milliseconds, only TLS legitimately needs longer.
 *
 * @param ms Limit in milliseconds, MODEM_TIMEOUT is the library default.
 * @returns void.
 */
void SetModemWait(unsigned long ms) {                                 // sets the answer limit of the WiFi chip
    modem.timeout(ms);                                                // applies to every following modem command
}

/**
 * Tells whether EU summer time is in force: from the last Sunday of March to
 * the last Sunday of October, both at 01:00 UTC.
 *
 * @param utc Seconds since the Unix epoch in UTC.
 * @returns True during summer time.
 */
static bool isSummerTime(uint32_t utc) {                              // true between the last Sundays of March and October, 01:00 UTC
    const int m = month(utc);                                         // month, 1-12
    if (m < 3 || m > 10) return false;                                // November to February: always winter time
    if (m > 3 && m < 10) return true;                                 // April to September: always summer time
    const int wd = weekday(utc);                                      // day of the week, 1 = Sunday
    const int lastSunday = day(utc) - (wd - 1);                       // date of the latest Sunday, today included
    const bool changed = lastSunday >= 25 && (wd != 1 || hour(utc) >= 1);// the month's last Sunday 01:00 UTC has passed
    return (m == 3) ? changed : !changed;                             // March switches summer time on, October switches it off
}

/**
 * Sets the NTP client's offset to the local time valid right now.
 *
 * @returns void.
 */
static void applyTimezone() {                                         // keeps the clock on local time, summer and winter
    const uint32_t utc = RTC_TimeClient.getEpochTime() - g_tzOffset;  // current time without any offset
    g_tzOffset = (NET_TIMEZONE + (isSummerTime(utc) ? 1 : 0)) * 3600L; // offset valid at this moment
    RTC_TimeClient.setTimeOffset(g_tzOffset);                         // hand it to the NTP client
}

/**
 * Pauses for a short interval while allowing background tasks to run
 * (yield() in a tight loop) - used for network retry/DHCP polling delays.
 *
 * @param ms Milliseconds to wait.
 * @returns void — blocks for ms milliseconds, yielding, as a side effect.
 */
static void WaitWithYield(uint32_t ms) {                            // busy-waits for ms while yielding to background tasks
    unsigned long start = millis();                                  // start timestamp
    while ((millis() - start) < ms) {                                 // loop until the requested duration has elapsed
        yield();                                                       // let background tasks (WiFi stack, etc.) run
    }
}

/**
 * Initialises the network stack: starts the WiFi handshake, blocks up to
 * NET_CONNECT_TIMEOUT s for WL_CONNECTED, and on success stamps the
 * connect time and triggers the first RTC_Begin(). On failure, schedules
 * a one-shot Reconnect after NET_RETRY_DELAY s. Registers Check() as a
 * locked repeating health-check task regardless of outcome, so the
 * system self-heals after setup. Call once in setup().
 *
 * @returns void — initializes WiFi/NTP and schedules the health-check task as a side effect.
 */
void Setup() {                                                        // initializes the network stack at boot
    Connect();                                                         // start the WiFi handshake

    uint8_t ticks = (uint8_t)(NET_CONNECT_TIMEOUT * 2);                // 500ms ticks within the connect timeout
    uint8_t elapsed = 0;                                               // ticks actually consumed (diagnostic only)

    while (!IsConnected() && ticks > 0) {                              // block until connected or timeout
        WaitWithYield(500);                                            // wait one tick, yielding
        ticks--;                                                        // consume one tick
        elapsed++;                                                      // track elapsed ticks
    }
    (void)elapsed;                                                     // unused beyond tracking, silence the warning

    if (IsConnected()) {                                               // WiFi came up within the timeout
        NET_WifiSt = netWifiOK;                                        // mark WiFi state as OK
        IPAddress ip = getIP();                                        // wait for a DHCP-assigned IP
        APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", "Setup", "WiFi connected, IP [%d.%d.%d.%d] RSSI [%d] dBm",
            ip[0], ip[1], ip[2], ip[3], (int)WiFi.RSSI());             // log the successful connection

        RTC_Begin();                                                    // start the NTP sync
        setConnectTime(false);                                         // stamp the connect time
    } else {                                                            // WiFi did not connect within the timeout
        NET_WifiSt = netWifiRetrying;                                  // mark WiFi state as retrying
        APP::termMsgLog(APP_LOG_WRN, APP_SRC_NET, "NET", "Setup", "WiFi connect FAILED after [%d] s - retrying in background", NET_CONNECT_TIMEOUT); // log the failure

        SCHED::AddTask("NET_Setup", "Reconnect", Reconnect, SCHED::Unit::S, NET_RETRY_POLL, NET_RETRY_POLL, true); // locked: an LED animation ending must never cancel the retry
    }

    SCHED::AddTask("NET_Setup", "NET_Check", Check, SCHED::Unit::S, NET_CHECK_TIME, 0, true); // register the locked repeating health check
}

/**
 * Periodic background health check, locked (survives KillAllUnlocked()).
 * Skips entirely while UDPRAW is streaming. On disconnect: issues an
 * immediate Connect(), clears the connect stamp, and schedules a one-shot
 * unlocked Reconnect. On regain (ConnectTime[_YY] == 0 sentinel):
 * restores UDPRAW/APP/DIF ports, re-arms NTP if it was retrying, and
 * saves the connect stamp.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — reacts to WiFi drop/regain as a side effect.
 */
void Check(SCHED::TaskId taskId) {                                   // periodic WiFi health check, detects drop/regain
    (void)taskId;                                                      // unused parameter, silence the warning
    DLOGV_NET("tick, WifiSt=[%d] connected=[%d]", (int)NET_WifiSt, (int)IsConnected()); // verbose log of this tick's state
    if (UDPRAW::State.Status) return;                                  // skip entirely while ambilight is streaming

    if (!IsConnected()) {                                              // WiFi is currently down
        if (NET_WifiSt != netWifiRetrying) {                           // not already retrying - a fresh drop
            DLOG_NET("WiFi drop detected - reconnecting, checking every [%lu] s", NET_RETRY_POLL); // log the drop
            NET_WifiSt = netWifiRetrying;                              // mark WiFi state as retrying
            Connect();                                                // kick off a fresh connection attempt right away
            setConnectTime(true);                                     // mark the connect timestamp as "reset"

            SCHED::AddTask("NET_Check", "Reconnect", Reconnect, SCHED::Unit::S, NET_RETRY_POLL, NET_RETRY_POLL, true); // locked: an LED animation ending must never cancel the retry
        }
    } else {                                                            // WiFi is currently up
        if (NET_WifiSt != netWifiOK || NET::Wifi.ConnectTime[_YY] == 0) { // the link is back, or the connect time was never recorded
            const bool relinked = (NET_WifiSt != netWifiOK);          // only a real reconnect needs its sockets reopened
            DLOG_NET("WiFi regained - restoring UDP ports%s", (RTC_Status == rtcRETRY) ? " and re-arming NTP" : ""); // log the regain
            NET_WifiSt = netWifiOK;                                   // mark WiFi healthy again
            if (relinked) {                                           // sockets do not survive a WiFi drop
                UDPRAW::UdpSet();                                     // reopen the ambilight socket
                APP::UdpSet();                                        // reopen the phone-app socket
                DIF::UdpSet();                                        // reopen the diffuser socket
            }

            if (RTC_Status == rtcRETRY) {                             // NTP was waiting for WiFi
                RTC_Begin();                                            // re-arm the NTP sync
            }

            setConnectTime(false);                                     // save the fresh connect stamp
        }
    }
}

/**
 * Disconnects then re-issues WiFi.begin(). Non-blocking.
 *
 * @returns void — restarts the WiFi connection attempt as a side effect.
 */
void Connect() {                                                      // disconnects and re-issues WiFi.begin(), non-blocking
    WiFi.disconnect();                                                 // drop any existing association first
    char ssidBuf[64], passBuf[64];                                     // decoded PROGMEM credential buffers
    strcpy_P(ssidBuf, WIFI_SSID);                                      // copy the SSID out of PROGMEM
    strcpy_P(passBuf, WIFI_PASS);                                      // copy the password out of PROGMEM
    DLOG_NET("WiFi.begin(\"%s\")", ssidBuf);                          // log the attempt (name only, never the password)
    g_lastBegin = millis();                                           // remember when this attempt started
    WiFi.setTimeout(TimeNow == 0 ? NET_CONNECT_TIMEOUT * 1000UL : NET_BEGIN_WAIT_MS); // booting: wait for the link; running: return at once, the WiFi chip keeps connecting in the background
    WiFi.begin(ssidBuf, passBuf);                                      // start the WiFi handshake
}

/**
 * Shared WiFi status cache, refreshed at most once per NET_CHECK_INTERVAL
 * ms - avoids APP::Loop()/DIF::Loop()/UDPRAW::Loop() each polling
 * IsConnected() independently (up to 3 calls/cycle instead of 1).
 *
 * @returns Cached WiFi connectivity state.
 */
bool Connected_Cached() {                                            // throttled, shared WiFi connectivity check
    if (TimeNow - NET_LastCheck >= NET_CHECK_INTERVAL) {               // cache expired - due for a refresh
        NET_Connected = IsConnected();                                 // refresh the cached value
        NET_LastCheck = TimeNow;                                       // record the refresh timestamp
    }
    return NET_Connected;                                              // the cached (possibly just-refreshed) value
}

/**
 * Polls WiFi.localIP() until a valid (non-zero) address is assigned - the
 * DHCP lease may take a second or two after WL_CONNECTED. Polls every
 * 500ms for up to NET_IP_TIMEOUT seconds.
 *
 * @returns Assigned IPAddress, or (0,0,0,0) on timeout.
 */
IPAddress getIP() {                                                  // polls for a valid DHCP-assigned IP, with timeout
    uint8_t ticks = (uint8_t)(NET_IP_TIMEOUT * 2);                     // 500ms ticks within the IP timeout
    IPAddress ip  = WiFi.localIP();                                    // current (possibly still zero) IP

    while (ip == IPAddress(0, 0, 0, 0) && ticks > 0) {                 // block until a real IP appears or timeout
        WaitWithYield(500);                                            // wait one tick, yielding
        ticks--;                                                        // consume one tick
        ip = WiFi.localIP();                                            // re-check the IP
    }

    return ip;                                                          // the resolved IP, or still-zero on timeout
}

/**
 * WiFi connectivity test - use in all modules.
 *
 * @returns true if WiFi.status() == WL_CONNECTED.
 */
bool IsConnected() { return WiFi.status() == WL_CONNECTED; }        // raw WiFi connectivity test, used throughout

/**
 * Current WiFi signal strength in real dBm - unlike TELEM_LINK's
 * rssi_bucket (0-4, coarse), this is the raw reading, clamped into an
 * int8_t (realistic WiFi RSSI is always within -100..0, but the clamp
 * is defensive against a disconnected/undefined reading rather than
 * trusting the radio never to report outside that range).
 *
 * @returns Current RSSI, dBm.
 */
int8_t RssiDbm() {                                                   // current WiFi RSSI in real dBm, clamped
    long rssi = WiFi.RSSI();                                           // raw reading from the radio
    if (rssi < -128) rssi = -128;                                      // clamp to int8_t range
    if (rssi > 127)  rssi = 127;                                       // clamp to int8_t range
    return (int8_t)rssi;                                               // narrow to the wire type
}

/**
 * Fixed per-deployment id (MQTT_DEVICE_ID_VALUE, WiFiCredentials.h), cached
 * after the first call. Used to build this board's MQTT topic path (see
 * Globals.h) - see Net.h's DeviceId() comment for why this isn't derived
 * from the WiFi MAC.
 *
 * @returns The cached fixed per-deployment device id string.
 */
const char* DeviceId() {                                            // returns the cached fixed per-deployment MQTT device id
    static char id[MQTT_DEVICE_ID_MAX];                                // cached id buffer, persists across calls
    static bool have = false;                                          // true once the buffer has been populated
    if (!have) {                                                        // first call this boot
        strcpy_P(id, MQTT_DEVICE_ID);                                  // copy the id out of PROGMEM
        have = true;                                                    // mark as populated
    }
    return id;                                                          // the cached id string
}

/**
 * One-shot retry task: self-kills immediately, then blocks up to
 * NET_CONNECT_TIMEOUT s (or just 1 tick if UDPRAW is streaming, so an
 * active ambilight stream isn't starved - WaitWithYield() never services
 * UDPRAW::Loop()) for reconnect. On success, restores every UDP port and
 * re-syncs NTP; on failure, re-arms itself after NET_RETRY_DELAY s.
 *
 * @param taskId This task's own scheduler id, killed immediately (one-shot).
 * @returns void — attempts a blocking reconnect and restores state on success as a side effect.
 */
void Reconnect(SCHED::TaskId taskId) {                               // one-shot blocking WiFi reconnect retry
    SCHED::KillId(taskId);                                            // this run is the retry, it re-arms itself below if needed

    // Runs every NET_RETRY_POLL seconds while the link is down: a quick look at
    // the link each time, a fresh WiFi.begin() only every NET_RETRY_DELAY.
    if (!IsConnected() && millis() - g_lastBegin >= NET_RETRY_DELAY * 1000UL) Connect(); // the last attempt had its chance, start a new one

    if (IsConnected()) {                                                // reconnect succeeded
        DLOG_NET("reconnected after retry");                            // log the success
        NET_WifiSt = netWifiOK;                                         // mark WiFi state as OK
        getIP();                                                         // wait for a fresh DHCP-assigned IP

        RTC_Begin();                                                    // re-sync NTP
        setConnectTime(false);                                          // save the fresh connect stamp
        UDPRAW::UdpSet();                                                // restore the ambilight UDP port
        APP::UdpSet();                                                  // restore the app UDP port
        DIF::UdpSet();                                                  // restore the diffuser UDP port
    } else {                                                             // reconnect failed within the timeout
        DLOG_NET("still down - looking again in [%lu] s", NET_RETRY_POLL); // log the wait
        SCHED::AddTask("Reconnect", "Reconnect", Reconnect, SCHED::Unit::S, NET_RETRY_POLL, NET_RETRY_POLL, true); // locked: an LED animation ending must never cancel the retry
    }
}

/**
 * Performs a blocking NTP sync (NET_CONNECT_TIMEOUT s ceiling, or 1 tick
 * while UDPRAW is streaming) and arms the parse/resync tasks. Guarded
 * against re-entrancy and skipped entirely if the time is already set
 * (NTPClient throttles updates at 60s anyway). On success: applies the
 * timezone offset, parses immediately, registers a 1s RTC_Parse ticker
 * and a 6h RTC_Resync, both locked. On failure: schedules RTC_RetryTask
 * after NET_RTC_RETRY s.
 *
 * @returns void — performs the NTP sync and arms follow-up tasks as a side effect.
 */
void RTC_Begin() {                                                    // performs a blocking NTP sync and arms follow-up tasks
    static bool syncing = false;                                       // re-entrancy guard, persists across calls
    if (syncing) return;                                              // already inside a sync attempt
    if (SCHED::IsTaskNameActive("RTC_RetryTask")) return;             // a retry is already queued - do not block or queue a second one

    if (NET::Date.time[_YY] > 0 && RTC_Status == rtcOK) {              // already synced and healthy
        return;                                                         // nothing to do
    }

    if (!IsConnected()) {                                               // can't sync without WiFi
        RTC_Status = rtcRETRY;                                          // mark as waiting to retry
        SCHED::AddTask("NET_RTC_Begin", "RTC_RetryTask", RTC_RetryTask, SCHED::Unit::S, NET_RTC_RETRY, NET_RTC_RETRY, true); // locked: must survive animations ending
        return;                                                       // nothing to do without WiFi
    }

    syncing = true;                                                   // guard against re-entry

    RTC_TimeClient.begin();                                             // start the NTP client

    bool ok      = false;                                               // whether the sync succeeded
    uint8_t ticks = (uint8_t)(NET_CONNECT_TIMEOUT * 2);               // full wait while booting (half-second steps)
    if (TimeNow != 0) ticks = 1;                                      // loop() is running: one try per retry, otherwise an unreachable NTP server freezes the lights for up to 30 s

    while (ticks-- > 0) {                                             // try until synced or out of attempts
        if (RTC_TimeClient.update() &&
            RTC_TimeClient.getEpochTime() > 100000UL) {                // update succeeded and the epoch looks sane
            ok = true;                                                  // mark as successful
            break;                                                      // stop polling
        }
        WaitWithYield(500);                                             // wait one tick, yielding
    }

    if (!ok) {                                                          // sync failed within the timeout
        NET::Date.time[_HH] = NET::Date.time[_MI] = NET::Date.time[_SS] = 0; // clear the time fields
        NET::Date.time[_DD] = NET::Date.time[_MM] = NET::Date.time[_YY] = 0; // clear the date fields

        RTC_Status = rtcRETRY;                                          // mark as waiting to retry
        syncing    = false;                                             // exit the guarded section
        APP::termMsgLog(APP_LOG_WRN, APP_SRC_RTC, "NET", "RTC_Begin", "NTP sync FAILED - retrying in [%d] s", NET_RTC_RETRY); // log the failure
        SCHED::AddTask("NET_RTC_Begin", "RTC_RetryTask", RTC_RetryTask, SCHED::Unit::S, NET_RTC_RETRY, NET_RTC_RETRY, true); // locked: must survive animations ending
        return;                                                       // give up for now
    }

    RTC_Status = rtcOK;                                               // time is valid
    applyTimezone();                                                  // switch the clock to local time
    RTC_Parse(SCHED::TASK_ID_NONE);                                     // parse the epoch into NET::Date.time[] immediately

    if (NET::Date.time[_YY] > 0) {                                      // the parse produced a sane year
        if (!SCHED::IsTaskNameActive("RTC_Parse")) {                  // first successful sync only - never duplicate the clock tasks
            SCHED::AddTask("NET_RTC_Begin", "RTC_Parse", RTC_Parse, SCHED::Unit::S, 1UL, 0, true); // refresh the cached date/time every second
            SCHED::AddTask("NET_RTC_Begin", "RTC_Resync", RTC_Resync, SCHED::Unit::S, NET_RTC_RESYNC, NET_RTC_RESYNC, true); // force a periodic NTP resync
        }

        setConnectTime(false);                                          // save the fresh connect stamp
        APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", "RTC_Begin", "NTP synced, date [%02d/%02d/%d] time [%02d:%02d:%02d]",
            NET::Date.time[_DD], NET::Date.time[_MM], NET::Date.time[_YY],
            NET::Date.time[_HH], NET::Date.time[_MI], NET::Date.time[_SS]); // log the successful sync
    }

    syncing = false;                                                    // exit the guarded section
}

/**
 * True UTC epoch, local offset removed. Kept for the fault-detection NTP
 * check.
 *
 * @returns Seconds since the Unix epoch in UTC, or 0 when never synced.
 */
uint32_t RTC_EpochUTC() {                                             // returns the true UTC epoch, local offset removed
    const uint32_t local = RTC_TimeClient.getEpochTime();               // locally-offset epoch from the NTP client
    if (local < (uint32_t)RTC_EPOCH_SANE) return 0;                     // not yet synced (sanity floor not met)
    return local - (uint32_t)g_tzOffset;                              // remove the local offset to get true UTC
}

/**
 * 1-second repeating task: unpacks the NTP epoch into NET::Date.time[].
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — updates NET::Date.time[] as a side effect.
 */
void RTC_Parse(SCHED::TaskId taskId) {                                // unpacks the current NTP epoch into NET::Date.time[]
    (void)taskId;                                                       // unused parameter, silence the warning
    applyTimezone();                                                  // follows the summer/winter change within one second
    const time_t raw = RTC_TimeClient.getEpochTime();                 // current local time

    NET::Date.time[_HH] = hour(raw);                                    // extract the hour
    NET::Date.time[_MI] = minute(raw);                                  // extract the minute
    NET::Date.time[_SS] = second(raw);                                  // extract the second
    NET::Date.time[_DD] = day(raw);                                     // extract the day of month
    NET::Date.time[_MM] = month(raw);                                   // extract the month
    NET::Date.time[_YY] = (uint8_t)(year(raw) - 2000);                  // extract the year, stored as an offset from 2000
}

/**
 * 6-hour repeating task: forces an NTP re-sync to prevent drift, then
 * refreshes the WiFi connect timestamp.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — forces an NTP resync and refreshes the connect stamp as a side effect.
 */
void RTC_Resync(SCHED::TaskId taskId) {                               // forces a periodic NTP resync to prevent clock drift
    (void)taskId;                                                       // unused parameter, silence the warning
    if (!IsConnected()) return;                                        // can't resync without WiFi

    DLOGV_NET("forcing periodic NTP resync (anti-drift)");             // verbose log of the forced resync
    RTC_TimeClient.forceUpdate();                                       // force an immediate NTP update
    setConnectTime(false);                                              // refresh the connect stamp
}

/**
 * One-shot retry task that re-attempts NTP sync.
 *
 * @param taskId This task's own scheduler id, killed immediately (one-shot).
 * @returns void — self-kills and retries RTC_Begin() as a side effect.
 */
void RTC_RetryTask(SCHED::TaskId taskId) {                            // one-shot NTP retry, re-attempts RTC_Begin()
    SCHED::KillId(taskId);                                              // self-kill immediately - this task never repeats itself
    DLOG_NET("NTP retry firing");                                       // log the retry attempt
    RTC_Status = rtcOK;                                                 // optimistically clear the retry status before re-attempting
    RTC_Begin();                                                        // re-attempt the sync
}

/**
 * Saves or clears the WiFi connect timestamp in NET::Wifi.ConnectTime[].
 *
 * @param reset true zeroes every field; false copies NET::Date.time[] only
 *              if the RTC is synced (NET::Date.time[_YY] > 0), otherwise
 *              also zeroes - ConnectTime[_YY] == 0 is the sentinel Check()
 *              uses to detect a fresh reconnect requiring port re-init.
 * @returns void — updates NET::Wifi.ConnectTime[] as a side effect.
 */
void setConnectTime(bool reset) {                                    // saves or clears the WiFi connect timestamp
    const bool synced = (NET::Date.time[_YY] > 0);                     // whether the RTC currently holds a synced time
    const bool set    = (!reset && synced);                            // whether to actually copy the current time

    DLOGV_NET("reset=[%d] synced=[%d] -> ConnectTime[_YY]=[%d] (0 = Check() will treat as fresh reconnect)", (int)reset, (int)synced, set ? NET::Date.time[_YY] : 0); // verbose log of the decision

    NET::Wifi.ConnectTime[_HH] = set ? NET::Date.time[_HH] : 0;        // save or clear the hour
    NET::Wifi.ConnectTime[_MI] = set ? NET::Date.time[_MI] : 0;        // save or clear the minute
    NET::Wifi.ConnectTime[_SS] = set ? NET::Date.time[_SS] : 0;        // save or clear the second
    NET::Wifi.ConnectTime[_DD] = set ? NET::Date.time[_DD] : 0;        // save or clear the day
    NET::Wifi.ConnectTime[_MM] = set ? NET::Date.time[_MM] : 0;        // save or clear the month
    NET::Wifi.ConnectTime[_YY] = set ? NET::Date.time[_YY] : 0;        // save or clear the year (the Check() sentinel field)
}

/**
 * DIAG_HEALTH CAT_NET - logs this module's full state: WiFi config/
 * credentials (password length only, never the value - see Connect()'s
 * own "SSID only, never the password" rule), connection state, and
 * NTP/RTC sync. Gateway/netmask/MAC are skipped - no other call site in
 * this port reads WiFi.gatewayIP()/subnetMask()/macAddress(), so they're
 * unproven on this board's WiFiS3 core rather than a deliberate omission.
 *
 * @returns void — logs the NET diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    char ssidBuf[64], passBuf[64];                                      // scratch buffers for the PROGMEM SSID/password
    strcpy_P(ssidBuf, WIFI_SSID);                                       // copy the SSID out of PROGMEM
    strcpy_P(passBuf, WIFI_PASS);                                       // copy the password out of PROGMEM - length only is ever logged
    const bool wifiOk = (WiFi.status() == WL_CONNECTED);                // current WiFi connectivity
    const IPAddress ip = wifiOk ? WiFi.localIP() : IPAddress(0, 0, 0, 0); // current local IP, zeroed if not connected


    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "==== NET  config ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "SSID [%s]",             ssidBuf); // configured SSID
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Pass [%d chars]",       (int)strlen(passBuf)); // password length only - never the value
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Check every [%lu] s",   NET_CHECK_TIME); // periodic health-check interval
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Connect timeout [%lu] s", NET_CONNECT_TIMEOUT); // initial connect timeout
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Retry delay [%lu] s",   NET_RETRY_DELAY); // reconnect retry delay
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Timezone [%d] h",       (int)(g_tzOffset / 3600)); // offset in force, summer time included

    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "==== NET  state ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "WiFi [%s] status code [%d]", wifiOk ? "CONNECTED" : "DOWN", (int)WiFi.status()); // link state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Cached status [%d] cached connected [%s]", (int)NET_WifiSt, NET_Connected ? "ON" : "OFF"); // cached connectivity
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Last check [%lu] ms ago", TimeNow - NET_LastCheck); // last cache refresh
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "IP [%d.%d.%d.%d]",      ip[0], ip[1], ip[2], ip[3]); // current IP
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Signal [%d] dBm",       (int)WiFi.RSSI()); // signal strength
    APP::termMsgLog(APP_LOG_INF, APP_SRC_NET, "NET", __func__, "Connected [%s%d:%s%d:%s%d] [%s%d-%s%d-%d]", // last connect timestamp
        TIMEFIELD(NET::Wifi.ConnectTime, _HH), TIMEFIELD(NET::Wifi.ConnectTime, _MI), TIMEFIELD(NET::Wifi.ConnectTime, _SS),
        TIMEFIELD(NET::Wifi.ConnectTime, _DD), TIMEFIELD(NET::Wifi.ConnectTime, _MM), NET::Wifi.ConnectTime[_YY] + 2000);

    APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", __func__, "==== NET  RTC ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", __func__, "Device time [%s%d:%s%d:%s%d]", // device time
        TIMEFIELD(NET::Date.time, _HH), TIMEFIELD(NET::Date.time, _MI), TIMEFIELD(NET::Date.time, _SS));
    APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", __func__, "Device date [%s%d-%s%d-%d]", // device date
        TIMEFIELD(NET::Date.time, _DD), TIMEFIELD(NET::Date.time, _MM), NET::Date.time[_YY] + 2000);
    APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", __func__, "Epoch UTC [%lu]",   NET::RTC_EpochUTC()); // UTC epoch
    APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", __func__, "NTP sync [%s]",     // sync status
        (RTC_Status == rtcOK) ? "OK" : (RTC_Status == rtcRETRY) ? "RETRY" : (RTC_Status == rtcRETRYING) ? "RETRYING" : "UNKNOWN");
    APP::termMsgLog(APP_LOG_INF, APP_SRC_RTC, "NET", __func__, "Resync every [%lu] s, retry every [%lu] s", NET_RTC_RESYNC, NET_RTC_RETRY); // resync/retry cadence
    if (NET::RTC_EpochUTC() < RTC_EPOCH_SANE) {                          // never synced to a sane time
        APP::termMsgLog(APP_LOG_WRN, APP_SRC_RTC, "NET", __func__, "Clock never synced [ON]"); // warn
    }
}

} // namespace NET
