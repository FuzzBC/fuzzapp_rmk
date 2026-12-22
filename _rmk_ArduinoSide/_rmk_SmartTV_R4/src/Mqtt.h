#pragma once                                                          // include this header only once per source file
/**
 * File: Mqtt.h
 * Description: HiveMQ Cloud link (TLS 8883), Link B's automatic fallback
 *              when UDP isn't live. Adapted from _FuZzAPP_SmartTV_R4.ino's
 *              MQTT namespace (~220 lines) to the redesigned wire format
 *              (01_PROTOCOL.md SS5): two one-way topics
 *              (fuzz/<deviceId>/b/c2d, .../d2c) carrying raw v1 frame
 *              bytes, replacing the original's single self-tagged duplex
 *              topic + ASCII command text. No more sender-tag byte or "is
 *              this my own echo" check - the topic split makes that class
 *              of bug structurally impossible; no more base64 - v1 frames
 *              are binary already.
 * Author: FuzzBC
 * Date: 2026-08-27
 */
#include <Arduino.h>                                                    // byte/size_t types used by Callback()/Publish()

namespace MQTT {                                                        // HiveMQ Cloud MQTT transport subsystem namespace

void Setup();                                                           // builds the topic strings, configures the TLS client, connects
void Loop();                                                            // services the MQTT client, triggers Reconnect() as needed
void Callback(char* topic, byte* payload, unsigned int length);        // library callback - forwards a received C2D frame to APP::dispatchFrame()
void Publish(const uint8_t* buf, size_t len);                          // publishes a raw v1 frame to the D2C topic
void Reconnect();                                                       // (re)connects to the broker and resubscribes to the C2D topic

// Topic this board subscribes to (controller->device). Exposed so
// MqttCred::SetCredentials() can (re)subscribe after a credential-verify
// connect, same as Reconnect() does.
const char* Topic_C2D();                                                // returns the built C2D topic string

void Debug();                                                           // DIAG_HEALTH CAT_MQTT - logs this module's full state, see Diag.cpp

} // namespace MQTT
