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

/**
 * Parse advertisement and record the sighting.
 *
 * Apple Find My payload layout (matches ManufacturerDataParser.kt — the
 * md string here INCLUDES the 2-byte company id):
 *   md[0..1] company id (0x4C 0x00)
 *   md[2]    type (0x12 = Find My offline finding)
 *   md[3]    length (0x19)
 *   md[4]    status byte — bit 2 (0x04) = separated from owner
 *   md[5..10] first 6 bytes of rotating public key (fingerprint source)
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
      if (md.size() >= 2) {
        uint16_t cid = (uint8_t)md[0] | ((uint8_t)md[1] << 8);
        if (cid == 0x004C && md.size() >= 4) {   // Apple
          uint8_t typ = (uint8_t)md[2];
          if (typ == 0x12 && md.size() >= 5) {   // Find My OFFLINE finding
            separated = (uint8_t)md[4] & 0x04;   // status byte = md[4]
            isTracker = true;
            type = "AirTag/FM";
            if (!label[0]) strncpy(label, type, 16);
            // fingerprint: first 5 bytes of pubkey at md[5..9]
            if (md.size() >= 10) {
              fmKey[0] = 'F'; fmKey[1] = 'M';
              memcpy(fmKey + 2, md.data() + 5, 5);
              useFmKey = true;
            }
          } else if (typ == 0x02 && md.size() >= 4 && (uint8_t)md[3] == 0x15) {
            type = "iBeacon";
            if (!label[0]) strncpy(label, type, 16);
          }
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
  bool ok = pScan->start(PHASE_MS[PH_BLE] / 1000, false, false);
  jout("{\"ev\":\"ble_start\",\"ok\":" + String(ok ? 1 : 0) + "}");
}

void stopScan() { NimBLEDevice::getScan()->stop(); }

}  // namespace ble
