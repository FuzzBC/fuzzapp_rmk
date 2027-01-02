#pragma once                                                          // include this header only once per source file
/**
 * File: TvNotify.h
 * Description: Text banners on the Samsung TV, through the "HA Notify" app
 *              that runs on it (HTTP, port 8099). tvNotify() only stores the
 *              banner and returns at once; TVNOTIFY::Tick() sends it in small
 *              steps, starts the TV app when it is not running and tries once
 *              more. Tick() also watches the states that send a banner by
 *              themselves: diffuser low, out of water or offline, humidity, room
 *              temperature and the 12 V supply; also a welcome when the TV
 *              turns on and the end of the diffuser's perfume mode, and
 *              the ambilight stream starting and ending, and the room's
 *              light level. Test()
 *              sends any of these banners on request.
 * Author: FuzzBC
 * Date: 2026-12-31
 */
#include <Arduino.h>                                                    // core Arduino types
#include <protocol_opcodes.h>                                         // Proto::AckResult

bool tvNotify(const char *title, const char *message, uint16_t seconds); // shows a banner on the TV; false = two are already waiting, nothing was stored

namespace TVNOTIFY {                                                    // TV banner namespace

void Tick(uint32_t now);                                                // call every loop(): watches the states and sends the waiting banners
Proto::AckResult Test(uint8_t kind);                                  // handles SET_TEST_NOTIFY: 1-23 sends that banner, 0 asks how the last test ended

} // namespace TVNOTIFY
