/**
 * File:        Bme.cpp
 * Description: BME280 temperature/humidity sensor driver (I2C, probed at
 *              0x76/0x77). Ported 1:1 from _FuZzAPP_SmartTV_R4.ino's BME
 *              namespace. Owns sensor detection/init at boot (Setup())
 *              and the periodic read task (Check()) that keeps
 *              BME::State.Temperature/Humidity current and notifies the
 *              app when either value changes.
 * Author:      FuzzBC
 * Date:        2026-08-27
 */
#include "Bme.h"                                                      // this file's own declarations
#include "Globals.h"                                                  // bme280sensor, BME::State
#include "AppLink.h"                                                  // APP::termMsgLog, APP::updStatus
#include "Debug.h"                                                    // DLOG_BME/DLOGV_BME macros
#include <math.h>                                                     // NAN

namespace BME {                                                       // BME280 sensor namespace

/**
 * Starts I2C, probes the sensor at 0x76/0x77, applies its settings and
 * performs an initial read, then registers Check() as a repeating task
 * every CheckTIME seconds. Call once in setup(). Falls back to the
 * library's default begin() (and a full I2C address scan for the debug
 * log) if neither address ACKs.
 *
 * @returns void — initializes the sensor and schedules Check() as a side effect.
 */
void Setup() {                                                        // probes/inits the BME280 sensor and schedules its poll task
    Wire.begin();                                                      // start the I2C bus
    uint8_t detectedAddr = 0;                                          // detected sensor address, 0 = none found
    for (uint8_t a = 0x76; a <= 0x77; a++) {                           // probe both possible BME280 addresses
        Wire.beginTransmission(a);                                     // start an I2C transmission to this address
        if (Wire.endTransmission() == 0) {                             // address ACKed - a device is present
            detectedAddr = a;                                          // remember the detected address
            break;                                                     // stop probing, found it
        }
    }

    if (detectedAddr) {                                                // a device ACKed at a known address
        BME280I2C::Settings s(
            BME280::OSR_X16, BME280::OSR_X1, BME280::OSR_X1,
            BME280::Mode_Normal, BME280::StandbyTime_500us,
            BME280::Filter_16, BME280::SpiEnable_False,
            (detectedAddr == 0x76) ? BME280I2C::I2CAddr_0x76 : BME280I2C::I2CAddr_0x77
        );                                                              // build sensor settings for the detected address

        bme280sensor.setSettings(s);                                   // apply the settings
        if (bme280sensor.begin()) {                                    // sensor library init succeeded
            float temp = 0.0f, hum = 0.0f, pres = 0.0f;                 // initial reading storage
            BME280::TempUnit tempUnit(BME280::TempUnit_Celsius);        // request Celsius
            BME280::PresUnit presUnit(BME280::PresUnit_Pa);             // request Pascals (unused beyond the call)
            bme280sensor.read(pres, temp, hum, tempUnit, presUnit);     // perform the initial read

            BME::State.Temperature = temp;                              // seed the shared state
            BME::State.Humidity = hum;                                  // seed the shared state

            APP::termMsgLog(APP_LOG_INF, APP_SRC_BME, "BME", "Setup", "sensor found on I2C address [0x%02X] temperature [%.1f C] humidity [%.1f %%]", detectedAddr, temp, hum); // log success
        } else {                                                        // ACKed but library init() failed
            APP::termMsgLog(APP_LOG_ERR, APP_SRC_BME, "BME", "Setup", "ACKed at I2C 0x%02X but library init() failed", detectedAddr); // log the failure
        }
    } else {                                                            // neither address ACKed - fall back to library default
        if (bme280sensor.begin()) {                                    // library's default begin() found something anyway
            float temp = 0.0f, hum = 0.0f, pres = 0.0f;                 // initial reading storage
            BME280::TempUnit tempUnit(BME280::TempUnit_Celsius);        // request Celsius
            BME280::PresUnit presUnit(BME280::PresUnit_Pa);             // request Pascals (unused beyond the call)
            bme280sensor.read(pres, temp, hum, tempUnit, presUnit);     // perform the initial read

            BME::State.Temperature = temp;                              // seed the shared state
            BME::State.Humidity = hum;                                  // seed the shared state

            APP::termMsgLog(APP_LOG_INF, APP_SRC_BME, "BME", "Setup", "sensor found (library default) temperature [%.1f C] humidity [%.1f %%]", temp, hum); // log success
        } else {                                                        // truly not found
            APP::termMsgLog(APP_LOG_ERR, APP_SRC_BME, "BME", "Setup", "sensor NOT found on I2C (no ACK on 0x76/0x77)"); // log the failure
        }
    }

    SCHED::AddTask("BME280_Setup", "Check", Check, SCHED::Unit::S, CheckTIME, 1, true); // register the periodic read task
}

/**
 * Periodic sensor read task - updates BME::State.Temperature/Humidity and
 * pushes to the app if either value changed since the last read. Called
 * automatically by the scheduler every CheckTIME seconds.
 *
 * @param taskId Scheduler task id (unused, required by the task signature).
 * @returns void — updates the shared BME state and notifies the app on change as a side effect.
 */
void Check(SCHED::TaskId taskId) {                                    // periodic temperature/humidity read + change notification
    (void)taskId;                                                       // unused parameter, silence the warning
    float temp(NAN), hum(NAN), pres(NAN);                               // this read's results, NAN until read succeeds
    BME280::TempUnit tempUnit(BME280::TempUnit_Celsius);                // request Celsius
    BME280::PresUnit presUnit(BME280::PresUnit_Pa);                     // request Pascals (unused beyond the call)
    bme280sensor.read(pres, temp, hum, tempUnit, presUnit);             // perform the read
    DLOGV_BME("read temp=[%.1f] hum=[%.1f] pres=[%.0f]", temp, hum, pres); // verbose log of the raw reading

    bool n = false;                                                     // true if either value actually changed
    // NaN never equals NaN, so a missing sensor would look "changed" on every
    // read without the isnan() pairs below.
    if (BME::State.Temperature != temp && !(isnan(BME::State.Temperature) && isnan(temp))) { // a real temperature change
        BME::State.Temperature = temp;                                  // commit the new value
        n = true;                                                        // mark as changed
    }
    if (BME::State.Humidity != hum && !(isnan(BME::State.Humidity) && isnan(hum))) { // a real humidity change
        BME::State.Humidity = hum;                                      // commit the new value
        n = true;                                                        // mark as changed
    }

    if (n) {                                                             // something actually changed
        DLOG_BME("changed - temp=[%.1f] hum=[%.1f]", temp, hum);        // normal-tier log of the change
        APP::updStatus("BME::Check");                                 // push the new climate values to the app
    }
}

/**
 * DIAG_HEALTH CAT_BME - logs this module's full state: config and the
 * last read temperature/humidity.
 *
 * @returns void — logs the BME280 diagnostics as a side effect.
 */
void Debug() {                                                        // prints this module's settings and live state
    APP::termMsgLog(APP_LOG_INF, APP_SRC_BME, "BME", __func__, "==== BME280  sensor ===="); // section header
    APP::termMsgLog(APP_LOG_INF, APP_SRC_BME, "BME", __func__, "Check every [%d] s", CheckTIME); // report check every
    APP::termMsgLog(APP_LOG_INF, APP_SRC_BME, "BME", __func__, "Temperature [%.1f] C humidity [%.1f] %%", BME::State.Temperature, BME::State.Humidity); // report temperature, humidity
}

} // namespace BME
