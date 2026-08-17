#include "radio_ble.h"
#include "config.h"
#include "brain.h"
#include "link.h"
#include "util.h"
#include <NimBLEDevice.h>

namespace ble {

// per-MAC stream throttle for link records (adv frames arrive continuously)
static RateGate gate(GATE_BLE_MS, 128);

// tracker service UUIDs — TrackerServiceDetector table (16-bit aliases)
struct SvcEntry { uint16_t uuid; const char* name; bool tracker; };
static const SvcEntry SVC_TABLE[] = {
  {0xFD5A, "SmartTag", true}, {0xFD6F, "FindMy", true},
  {0xFEED, "Tile", true},     {0xFE8C, "Chipolo", true},
  {0xFE8D, "Pebblebee", true},{0xFE8E, "Cube", true},
  {0xFE9F, "eufy", true},     {0xFEA0, "JioTag", true},
  {0xFE2C, "GoogleFMDN", true},
};
static const size_t SVC_N = sizeof(SVC_TABLE) / sizeof(SVC_TABLE[0]);

bool parseAppleMd(const uint8_t* md, size_t len, AppleParse& out) {
  // self-initializing: caller may pass an uninitialized AppleParse
  out.isTracker = false;
  out.separated = false;
  out.useFmKey  = false;
  memset(out.fmKey, 0, sizeof(out.fmKey));
  out.typeLabel = "";

  if (len < 4) return false;
  uint16_t cid = md[0] | ((uint16_t)md[1] << 8);
  if (cid != 0x004C) return false;              // Apple

  uint8_t typ = md[2];
  if (typ == 0x12 && len >= 5) {                // Find My OFFLINE finding
    out.isTracker = true;
    out.separated = (md[4] & 0x04) != 0;        // status byte = md[4]
    out.typeLabel = "AirTag/FM";
    // fingerprint: first 5 bytes of pubkey at md[5..9]
    if (len >= 10) {
      memcpy(out.fmKey, md + 5, 5);
      out.useFmKey = true;
    }
    return true;
  }
  if (typ == 0x02 && md[3] == 0x15) {           // iBeacon
    out.typeLabel = "iBeacon";
    return true;
  }
  return false;
}

/**
 * Parse advertisement and record the sighting. Apple manufacturer data is
 * decoded by parseAppleMd() above — layout documented there.
 */
class ScanCallbacks : public NimBLEScanCallbacks {
  void onScanEnd(const NimBLEScanResults& r, int reason) override {
    jout("{\"ev\":\"ble_end\",\"n\":" + String(r.getCount()) +
         ",\"reason\":" + String(reason) + "}");
  }
  void onResult(const NimBLEAdvertisedDevice* adv) override {
    int8_t rssi = adv->getRSSI();
    uint8_t key[7];
    memcpy(key, adv->getAddress().getVal(), 6);
    key[6] = K_BLE;

    char label[17] = "";
    std::string nm = adv->getName();
    if (!nm.empty()) strncpy(label, nm.c_str(), 16);

    bool isTracker = false, separated = false;
    const char* type = "";
    uint8_t fmKey[7];
    bool useFmKey = false;

    if (adv->haveServiceUUID()) {
      size_t n = adv->getServiceUUIDCount();
      if (n > 8) n = 8;
      for (size_t i = 0; i < n; i++) {
        NimBLEUUID got = adv->getServiceUUID(i);
        for (size_t k = 0; k < SVC_N; k++)
          if (got == NimBLEUUID(SVC_TABLE[k].uuid)) {
            type = SVC_TABLE[k].name;
            if (!label[0]) strncpy(label, type, 16);
            if (SVC_TABLE[k].tracker) isTracker = true;
            break;
          }
      }
    }

    if (adv->haveManufacturerData()) {           // ManufacturerDataParser
      std::string md = adv->getManufacturerData();
      AppleParse ap{};                           // value-init: all false/nullptr
      if (parseAppleMd((const uint8_t*)md.data(), md.size(), ap)) {
        if (ap.isTracker) isTracker = true;
        separated = ap.separated;
        type = ap.typeLabel;
        if (!label[0]) strncpy(label, ap.typeLabel, 16);
        if (ap.useFmKey) {
          fmKey[0] = 'F'; fmKey[1] = 'M';
          memcpy(fmKey + 2, ap.fmKey, 5);
          useFmKey = true;
        }
      }
    }

    char macS[18];
    hexMac(useFmKey ? fmKey + 2 : key, macS, sizeof(macS));
    const char* shown = label[0] ? label : macS;
    if (!label[0]) strncpy(label, macS, 16);

    if (useFmKey) {
      fmKey[6] = 'F';
      recordSighting(fmKey, shown, rssi, curPlace, isTracker, separated, false, K_BLE);
    } else {
      recordSighting(key, shown, rssi, curPlace, isTracker, separated, false, K_BLE);
    }
    nBleSeen++;

    // stream raw advertisement to phone (carry mode, rate-gated)
    if (gate.allow(key, millis())) {
      const std::vector<uint8_t>& payload = adv->getPayload();
      if (!payload.empty())
        clink::emitBleAdv(key, rssi, payload.data(), (uint8_t)payload.size());
    }
    jout("{\"ev\":\"ble\",\"id\":\"" + String(shown) + "\",\"mac\":\"" + String(macS) +
         "\",\"rssi\":" + String(rssi) +
         (type[0] ? ",\"type\":\"" + String(type) + "\"" : "") +
         (separated ? ",\"separated\":true" : "") + "}");
  }
};

// Scan callbacks must survive NimBLE deinit cycles: the scan object is
// destroyed by deinit(true), but a static instance stays valid and gets
// re-registered on every stackUp.
static ScanCallbacks scanCallbacks;

void startScan() {
  NimBLEScan* pScan = NimBLEDevice::getScan();
  pScan->setScanCallbacks(&scanCallbacks, false);   // re-registered each window
  pScan->setActiveScan(true);
  pScan->setMaxResults(0);
  // NimBLE-Arduino 2.x start() takes MILLISECONDS (NimBLEScan.cpp
  // "duration in milliseconds"); the old /1000 made this a 12 ms scan —
  // the "ble=1" near-zero catch rate of the live e2e session (findings F4).
  bool ok = pScan->start(PHASE_MS[PH_BLE], false, false);
  jout("{\"ev\":\"ble_start\",\"ok\":" + String(ok ? 1 : 0) + "}");
}

void stopScan() { NimBLEDevice::getScan()->stop(); }

}  // namespace ble
