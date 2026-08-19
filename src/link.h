/**
 * TailBait Companion — BLE GATT link to the TailBait Android app.
 *
 * Roles:
 *   - Owns NimBLE init at boot and runs a GATT server for the whole firmware
 *     lifetime (the client *scan* is owned by radio_ble and is time-sliced by
 *     the phase scheduler; the server stays connected across WiFi phases via
 *     controller software coexistence).
 *   - Streams records (TLV) over a notify characteristic from a drop-oldest
 *     ring buffer. In MODE_CARRY raw BLE/WiFi records are emitted; in
 *     MODE_SENTINEL only alerts + status are emitted.
 *   - Accepts control writes: time sync, mode switch, sniffer dwell, status poll.
 *
 * Record types (device -> phone), all little-endian, TLV framed on DATA chr:
 *   0x01 BLE_ADV      mac[6] rssi(i8) t(u32) advLen(u8) adv[]
 *   0x02 WIFI_PROBE   mac[6] rssi(i8) ch(u8) t(u32) ssidLen(u8) ssid[]
 *   0x03 WIFI_STA     mac[6] rssi(i8) ch(u8) t(u32)
 *   0x04 WIFI_BEACON  mac[6] rssi(i8) ch(u8) t(u32) ssidLen(u8) ssid[]
 *   0x05 ALERT        score255(u8) places(u8) flags(u8) labelLen(u8) label[]
 *                     flags: b0 tracker, b1 findMySeparated, b2 randomizedMac
 *   0x10 STATUS       fwMajor fwMinor mode subscribed tsync phase placeCount
 *                     devCount (u8 x7) then heap(u32) drops(u32) ble(u32)
 *                     wifi(u32) cycle(u32) dwell(u16) reserved(u16)
 *
 * t is epoch-ms when time-synced, otherwise device millis (since boot);
 * STATUS.tsync tells the phone which. Phone should SET_TIME immediately
 * after subscribing, before relying on timestamps.
 *
 * Control writes (phone -> device) on CTRL chr:
 *   0x01 SET_TIME  epochMs(u64)   0x02 SET_MODE mode(u8)
 *   0x03 FLUSH     (no payload, v1 no-op)   0x04 SET_CFG dwellMs(u16)
 *   0x05 REQ_STATUS
 */
#pragma once
#include <Arduino.h>
#include <stdint.h>
#include "config.h"

namespace clink {

// ---- lifecycle ----
void begin();          // load prefs (no NimBLE init — call once at boot)
void stackUp();        // init NimBLE + GATT server + advertising (BLE window open)
void stackDown();      // deinit NimBLE (BLE window close; ring buffer survives)
void pump();           // drain ring buffer into notifications (call from loop)

// ---- state ----
bool connected();
bool subscribed();     // phone is listening on DATA characteristic
uint8_t mode();        // MODE_SENTINEL / MODE_CARRY (NVS-persisted)
void setMode(uint8_t m);
uint16_t dwellMs();    // sniffer per-channel dwell (shared with radio_wifi)
void setDwellMs(uint16_t ms);
bool timeSynced();
void syncTimeMs(uint64_t epochMs);   // used by CTRL SET_TIME and console

// ---- record emitters (rate-gated by callers; no-op when unsendable) ----
void emitBleAdv(const uint8_t* mac, int8_t rssi, const uint8_t* adv, uint8_t advLen);
void emitWifiProbe(const uint8_t* mac, int8_t rssi, uint8_t ch,
                   const uint8_t* ssid, uint8_t ssidLen);
void emitWifiSta(const uint8_t* mac, int8_t rssi, uint8_t ch);
void emitWifiBeacon(const uint8_t* mac, int8_t rssi, uint8_t ch,
                    const uint8_t* ssid, uint8_t ssidLen, uint8_t bflags = 0);
// F12: association request record (client joining network w/ SSID)
void emitWifiAssoc(const uint8_t* mac, int8_t rssi, uint8_t ch,
                   const uint8_t* ssid, uint8_t ssidLen);
void emitAlert(const char* label, float score, uint8_t places,
               bool tracker, bool separated);

// ---- status snapshot pushed by main ----
struct StatusSnap { int8_t phase; uint8_t placeCount; uint8_t devCount;
                    uint32_t ble; uint32_t wifi; uint32_t cycle; };
void publishStatus(const StatusSnap& snap);      // notify now if subscribed
void storeStatus(const StatusSnap& snap);        // keep for REQ_STATUS

}  // namespace link
