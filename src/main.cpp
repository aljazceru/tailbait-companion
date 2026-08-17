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
  Serial.begin(115200);
  delay(200);

  wlLoad();

  // NimBLE init + GATT server + advertising; must precede any BLE scanning
  // (also loads persisted mode/dwell so the UI shows real state)
  clink::begin();
  ui::begin();

  jout("{\"ev\":\"boot\",\"fw\":" + String(TB_FW_MAJOR) + "." + String(TB_FW_MINOR) +
       ",\"mode\":\"" + (clink::mode() == MODE_CARRY ? "carry" : "sentinel") + "\"}");

  // first place fingerprint before first detections
  wifi::updatePlace();
  jout("{\"ev\":\"boot\",\"place\":" + String(curPlace) + "}");

  phase = PH_BLE; phaseStart = millis();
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
        ble::stopScan();          // stop client scan only; server stays up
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
      wifi::stop();
      analyze();
      cycleCount++;
      phase = PH_BLE; phaseStart = millis();
      ble::startScan();
      break;
    default: phase = PH_BLE;
  }

  ui::draw(false, phase);
}
