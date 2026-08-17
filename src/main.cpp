/**
 * TailBait Companion — main: phase scheduler + wiring.
 *
 * Radio cycle (unchanged from tailbait-esp32 v0):
 *   BLE scan (12s) -> promiscuous WiFi sniff (8s, now channel-hopping)
 *   -> AP scan place fingerprint (~2s) -> analyze -> repeat
 *
 * New in companion build:
 *   - NimBLE stack stays initialized for the whole firmware lifetime
 *     (GATT server for the phone link); the phase scheduler stops only the
 *     client *scan* during WiFi phases. Controller coexistence keeps a live
 *     link breathing through WiFi phases.
 *   - clink::pump() drains record stream; status snapshot pushed at 0.5 Hz.
 */
#include <Arduino.h>
#include "config.h"
#include "brain.h"
#include "link.h"
#include "radio_ble.h"
#include "radio_wifi.h"
#include "console.h"
#include "ui.h"
#include "util.h"

static Phase phase = PH_BLE;
static uint32_t phaseStart = 0;
static uint32_t lastStatusMs = 0;

static void pushStatus() {
  clink::StatusSnap s;
  s.phase = (int8_t)phase;
  s.placeCount = countPlaces();
  s.devCount = usedDeviceCount();
  s.ble = nBleSeen;
  s.wifi = nWifiSeen;
  s.cycle = cycleCount;
  clink::storeStatus(s);
  clink::publishStatus(s);
}

void setup() {
  Serial.setTxBufferSize(4096);   // N6: serial dropped lines under load
  Serial.begin(115200);
  delay(200);

  wlLoad();
  clink::begin();     // prefs only — NimBLE stack comes up with the BLE phase
  ui::begin();

  jout("{\"ev\":\"boot\",\"fw\":" + String(TB_FW_MAJOR) + "." + String(TB_FW_MINOR) +
       ",\"mode\":\"" + (clink::mode() == MODE_CARRY ? "carry" : "sentinel") + "\"," +
       "\"link\":\"" + String(TB_PERSISTENT_LINK ? "persistent" : "windowed") + "\"}");

#if TB_PERSISTENT_LINK
  // S3/C3: coex experiment — WiFi driver up FIRST, BT second, both stay up.
  wifi::ensureStarted();
  clink::stackUp();
#endif

  // first place fingerprint before first detections (v0 boot order: WiFi-only
  // first, then full teardown, then the BLE window opens)
  wifi::updatePlace();
#if !TB_PERSISTENT_LINK
  wifi::stop();
#endif
  jout("{\"ev\":\"boot\",\"place\":" + String(curPlace) + "}");

  phase = PH_BLE; phaseStart = millis();
#if !TB_PERSISTENT_LINK
  clink::stackUp();
#endif
  ble::startScan();
  ui::draw(true, phase);
}

void loop() {
  // serial console
  while (Serial.available()) consoleFeed((char)Serial.read());

  ui::buttons();
  clink::pump();
  if (millis() - lastStatusMs > 2000) { lastStatusMs = millis(); pushStatus(); }

  switch (phase) {
    case PH_BLE:
      if (millis() - phaseStart >= PHASE_MS[PH_BLE]) {
        ble::stopScan();
#if !TB_PERSISTENT_LINK
        clink::stackDown();   // BT fully down before WiFi phases (coex)
#endif
        phase = PH_SNIFF; phaseStart = millis();
      }
      break;
    case PH_SNIFF:
      wifi::sniff(PHASE_MS[PH_SNIFF]);   // blocking, channel-hopping
      phase = PH_PLACE; phaseStart = millis();
      break;
    case PH_PLACE:
      wifi::updatePlace();                // blocking AP scan
      phase = PH_ANALYZE; phaseStart = millis();
      break;
    case PH_ANALYZE:
#if !TB_PERSISTENT_LINK
      wifi::stop();                       // full teardown so BT can init
#endif
      analyze();
      cycleCount++;
      phase = PH_BLE; phaseStart = millis();
#if !TB_PERSISTENT_LINK
      clink::stackUp();                   // BLE window opens, phone reconnects
#endif
      ble::startScan();
      break;
    default: phase = PH_BLE;
  }

  ui::draw(false, phase);
}
