#include "link.h"
#include "util.h"
#include <NimBLEDevice.h>
#include <Preferences.h>

namespace clink {

// ---- record type ids ----
enum RecType : uint8_t {
  R_BLE_ADV = 0x01, R_WIFI_PROBE = 0x02, R_WIFI_STA = 0x03,
  R_WIFI_BEACON = 0x04, R_ALERT = 0x05, R_WIFI_ASSOC = 0x06, R_STATUS = 0x10,
};
enum CtrlType : uint8_t {
  C_SET_TIME = 0x01, C_SET_MODE = 0x02, C_FLUSH = 0x03,
  C_SET_CFG = 0x04, C_REQ_STATUS = 0x05,
};

// ---- state ----
static NimBLECharacteristic* dataChr = nullptr;
static NimBLECharacteristic* statChr = nullptr;
static bool connActive = false;
static bool dataSubscribed = false;
static uint16_t peerMtu = 23;
static uint8_t  curMode = MODE_SENTINEL;      // from NVS at boot
static uint16_t dwell = SNIFF_DWELL_MS_DEFAULT;
static bool     tsynced = false;
static uint64_t epochBase = 0;
static uint32_t msBase = 0;
static StatusSnap snap = { -1, 0, 0, 0, 0, 0 };
static uint32_t dropCount = 0;
static Preferences prefs;

// ---- ring buffer (TLV records, drop-oldest) ----
// Writers: NimBLE host task (BLE adv), WiFi task (frames), loop task
// (alerts). Reader: loop task (pump). Guarded with a spinlock.
static portMUX_TYPE ringMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t  ring[LINK_RING_SIZE];
static volatile size_t rHead = 0;   // write pos
static volatile size_t rTail = 0;   // read pos
static volatile size_t rUsed = 0;

static void ringSkipRecord() {  // drop oldest record
  if (rUsed < 2) { rHead = rTail = rUsed = 0; return; }
  size_t len = ring[(rTail + 1) % LINK_RING_SIZE];       // payload length
  size_t rec = 2 + len;
  if (rec > rUsed) { rHead = rTail = rUsed = 0; return; } // corrupt: reset
  rTail = (rTail + rec) % LINK_RING_SIZE;
  rUsed -= rec;
}

static void ringWrite(uint8_t type, const uint8_t* payload, uint8_t len) {
  size_t rec = 2 + (size_t)len;
  portENTER_CRITICAL(&ringMux);
  if (rec > LINK_RING_SIZE) { dropCount++; portEXIT_CRITICAL(&ringMux); return; }
  while (rUsed + rec > LINK_RING_SIZE) { ringSkipRecord(); dropCount++; }
  size_t pos = rHead;
  ring[pos] = type; pos = (pos + 1) % LINK_RING_SIZE;
  ring[pos] = len;  pos = (pos + 1) % LINK_RING_SIZE;
  for (uint8_t i = 0; i < len; i++) { ring[pos] = payload[i]; pos = (pos + 1) % LINK_RING_SIZE; }
  rHead = pos;
  rUsed += rec;
  portEXIT_CRITICAL(&ringMux);
}

static uint32_t stampNow() {
  return tsynced ? (uint32_t)(epochBase + (millis() - msBase)) : millis();
}

// ============================ GATT server ============================
class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* srv, NimBLEConnInfo& info) override {
    connActive = true;
    peerMtu = info.getMTU();
    jout("{\"ev\":\"link_connect\",\"mtu\":" + String(peerMtu) + "}");
    // Just Works SC bonding; after first pair the bond persists in NVS
    NimBLEDevice::startSecurity(info.getConnHandle());
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int reason) override {
    connActive = false;
    dataSubscribed = false;
    peerMtu = 23;
    jout("{\"ev\":\"link_disconnect\",\"reason\":" + String(reason) + "}");
    NimBLEDevice::startAdvertising();
  }
  void onMTUChange(uint16_t MTU, NimBLEConnInfo&) override {
    peerMtu = MTU;
    jout("{\"ev\":\"link_mtu\",\"mtu\":" + String(peerMtu) + "}");
  }
};

class DataCallbacks : public NimBLECharacteristicCallbacks {
  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo&, uint16_t sub) override {
    dataSubscribed = (sub & 0x0001) != 0;   // notifications
    jout("{\"ev\":\"link_subscribe\",\"on\":" + String(dataSubscribed ? 1 : 0) + "}");
  }
};

class CtrlCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* chr, NimBLEConnInfo&) override {
    NimBLEAttValue v = chr->getValue();
    const uint8_t* p = v.data();
    size_t n = v.size();
    if (n < 1) return;
    switch (p[0]) {
      case C_SET_TIME:
        if (n >= 9) {
          uint64_t ms = 0;
          for (int i = 8; i >= 1; i--) ms = (ms << 8) | p[i];
          syncTimeMs(ms);
        }
        break;
      case C_SET_MODE:
        if (n >= 2) setMode(p[1]);
        break;
      case C_FLUSH:
        break;   // ring drains automatically while subscribed
      case C_SET_CFG:
        if (n >= 3) setDwellMs((uint16_t)(p[1] | (p[2] << 8)));
        break;
      case C_REQ_STATUS:
        publishStatus(snap);
        break;
      default:
        break;
    }
  }
};

// ============================ lifecycle ============================
// Classic ESP32 coexistence note: the arduino-esp32 prebuilt libs do not
// support WiFi+NimBLE running simultaneously (esp_bt_controller_enable /
// esp_wifi_start assert in coex_core_enable in BOTH enable orders). The link
// is therefore windowed: the GATT server exists only during the BLE phase;
// WiFi records captured while the link is down are held in the ring buffer
// and flushed when the phone reconnects next window. On ESP32-S3/C3 (coex
// supported) a persistent stack can be restored by calling stackUp() once.

static bool stackAlive = false;

void begin() {
  // load persisted mode / dwell (NVS namespace created on first write)
  prefs.begin("tailbait", true);
  curMode = prefs.getUChar("mode", MODE_SENTINEL);
  dwell = prefs.getUShort("dwell", SNIFF_DWELL_MS_DEFAULT);
  prefs.end();
  if (curMode != MODE_SENTINEL && curMode != MODE_CARRY) curMode = MODE_SENTINEL;
}

void stackUp() {
  if (stackAlive) return;
  bool ok = NimBLEDevice::init("TailBait-Companion");
  if (!ok) { jout("{\"ev\":\"ble_init_fail\"}"); return; }
  NimBLEDevice::setSecurityAuth(true /*bonding*/, false /*mitm*/, true /*sc*/);

  NimBLEServer* srv = NimBLEDevice::createServer();
  srv->setCallbacks(new ServerCallbacks(), false);

  NimBLEService* svc = srv->createService(TB_LINK_SVC_UUID);
  dataChr = svc->createCharacteristic(TB_LINK_DATA_UUID, NIMBLE_PROPERTY::NOTIFY);
  dataChr->setCallbacks(new DataCallbacks());
  NimBLECharacteristic* ctrl = svc->createCharacteristic(TB_LINK_CTRL_UUID,
                                                         NIMBLE_PROPERTY::WRITE);
  ctrl->setCallbacks(new CtrlCallbacks());
  statChr = svc->createCharacteristic(TB_LINK_STAT_UUID,
                                      NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  // NimBLE 2.5: services start with the server; explicit start() is a no-op

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->addServiceUUID(TB_LINK_SVC_UUID);
  adv->enableScanResponse(true);
  adv->start();
  stackAlive = true;
  jout("{\"ev\":\"link_up\",\"svc\":\"" TB_LINK_SVC_UUID "\"}");
}

void stackDown() {
  if (!stackAlive) return;
  NimBLEDevice::getAdvertising()->stop();
  NimBLEDevice::deinit(true);   // frees server/characteristics; bonds persist in NVS
  dataChr = nullptr;
  statChr = nullptr;
  connActive = false;
  dataSubscribed = false;
  peerMtu = 23;
  stackAlive = false;
  jout("{\"ev\":\"link_down\"}");
}

void pump() {
  if (!dataChr || !dataSubscribed || !connActive) return;
  size_t mtuSpace = peerMtu > 3 ? peerMtu - 3 : 20;
  if (mtuSpace > 244) mtuSpace = 244;
  for (uint8_t n = 0; n < LINK_MAX_NOTIF_PER_PUMP; n++) {
    uint8_t buf[244];
    size_t used = 0;
    portENTER_CRITICAL(&ringMux);
    while (rUsed >= 2) {
      size_t rec = 2 + (size_t)ring[(rTail + 1) % LINK_RING_SIZE];
      if (rec > rUsed) { rHead = rTail = rUsed = 0; break; }   // corrupt: reset
      if (used > 0 && rec > mtuSpace - used) break;             // batch full
      if (used == 0 && rec > mtuSpace) {                        // can't ever send
        ringSkipRecord(); dropCount++;
        break;
      }
      size_t pos = rTail;                                       // copy + pop
      for (size_t i = 0; i < rec; i++) { buf[used + i] = ring[pos]; pos = (pos + 1) % LINK_RING_SIZE; }
      rTail = pos; rUsed -= rec; used += rec;
    }
    portEXIT_CRITICAL(&ringMux);
    if (used == 0) return;
    dataChr->notify(buf, used);   // several records per notification (N2/F13)
  }
}

// ============================ state ============================
bool connected()  { return connActive; }
bool subscribed() { return dataSubscribed; }
bool timeSynced() { return tsynced; }

uint8_t mode() { return curMode; }
void setMode(uint8_t m) {
  if (m != MODE_SENTINEL && m != MODE_CARRY) return;
  if (m == curMode) return;
  curMode = m;
  prefs.begin("tailbait", false);
  prefs.putUChar("mode", m);
  prefs.end();
  jout(String("{\"ev\":\"mode\",\"mode\":\"") +
       (m == MODE_CARRY ? "carry" : "sentinel") + "\"}");
}

uint16_t dwellMs() { return dwell; }
void setDwellMs(uint16_t ms) {
  if (ms < SNIFF_DWELL_MIN) ms = SNIFF_DWELL_MIN;
  if (ms > SNIFF_DWELL_MAX) ms = SNIFF_DWELL_MAX;
  if (ms == dwell) return;
  dwell = ms;
  prefs.begin("tailbait", false);
  prefs.putUShort("dwell", ms);
  prefs.end();
  jout("{\"ev\":\"dwell\",\"ms\":" + String(ms) + "}");
}

void syncTimeMs(uint64_t epochMs) {
  epochBase = epochMs;
  msBase = millis();
  tsynced = true;
  jout("{\"ev\":\"tsync\",\"epochSec\":" + String((uint32_t)(epochMs / 1000)) + "}");
}

// ============================ record emitters ============================
// Raw radio records are only streamed in carry mode (sentinel streams
// alerts/status only — its raw backlog would overflow any link after hours).
void emitBleAdv(const uint8_t* mac, int8_t rssi, const uint8_t* adv, uint8_t advLen) {
  if (curMode != MODE_CARRY || !advLen) return;
  uint8_t p[6 + 1 + 4 + 1 + 62];
  uint8_t n = 0;
  memcpy(p, mac, 6); n += 6;
  p[n++] = (uint8_t)rssi;
  uint32_t t = stampNow();
  memcpy(p + n, &t, 4); n += 4;
  p[n++] = advLen;
  uint8_t len = advLen > 62 ? 62 : advLen;
  memcpy(p + n, adv, len); n += len;
  ringWrite(R_BLE_ADV, p, n);
}

void emitWifiProbe(const uint8_t* mac, int8_t rssi, uint8_t ch,
                   const uint8_t* ssid, uint8_t ssidLen) {
  if (curMode != MODE_CARRY) return;
  uint8_t p[6 + 1 + 1 + 4 + 1 + 32];
  uint8_t n = 0;
  memcpy(p, mac, 6); n += 6;
  p[n++] = (uint8_t)rssi;
  p[n++] = ch;
  uint32_t t = stampNow();
  memcpy(p + n, &t, 4); n += 4;
  uint8_t sl = ssidLen > 32 ? 32 : ssidLen;
  p[n++] = sl;
  if (sl && ssid) { memcpy(p + n, ssid, sl); n += sl; }
  ringWrite(R_WIFI_PROBE, p, n);
}

void emitWifiSta(const uint8_t* mac, int8_t rssi, uint8_t ch) {
  if (curMode != MODE_CARRY) return;
  uint8_t p[6 + 1 + 1 + 4];
  memcpy(p, mac, 6);
  p[6] = (uint8_t)rssi; p[7] = ch;
  uint32_t t = stampNow();
  memcpy(p + 8, &t, 4);
  ringWrite(R_WIFI_STA, p, 12);
}

void emitWifiBeacon(const uint8_t* mac, int8_t rssi, uint8_t ch,
                    const uint8_t* ssid, uint8_t ssidLen, uint8_t bflags) {
  if (curMode != MODE_CARRY) return;
  uint8_t p[6 + 1 + 1 + 4 + 1 + 32 + 1];
  uint8_t n = 0;
  memcpy(p, mac, 6); n += 6;
  p[n++] = (uint8_t)rssi;
  p[n++] = ch;
  uint32_t t = stampNow();
  memcpy(p + n, &t, 4); n += 4;
  uint8_t sl = ssidLen > 32 ? 32 : ssidLen;
  p[n++] = sl;
  if (sl && ssid) { memcpy(p + n, ssid, sl); n += sl; }
  p[n++] = bflags;   // b0: privacy/encrypted (wardriving metadata)
  ringWrite(R_WIFI_BEACON, p, n);
}

// F12/N3: association/reassociation request — client MAC + SSID of the
// network it is JOINING, deterministic timing (unlike bursty probes).
// Modern Android probes carry an empty SSID for visible networks (N1),
// so this is the reliable "phone joined hotspot X" signal.
void emitWifiAssoc(const uint8_t* mac, int8_t rssi, uint8_t ch,
                   const uint8_t* ssid, uint8_t ssidLen) {
  if (curMode != MODE_CARRY) return;
  uint8_t p[6 + 1 + 1 + 4 + 1 + 32];
  uint8_t n = 0;
  memcpy(p, mac, 6); n += 6;
  p[n++] = (uint8_t)rssi;
  p[n++] = ch;
  uint32_t t = stampNow();
  memcpy(p + n, &t, 4); n += 4;
  uint8_t sl = ssidLen > 32 ? 32 : ssidLen;
  p[n++] = sl;
  if (sl && ssid) { memcpy(p + n, ssid, sl); n += sl; }
  ringWrite(R_WIFI_ASSOC, p, n);
}

void emitAlert(const char* label, float score, uint8_t places,
               bool tracker, bool separated) {
  uint8_t p[4 + 16];
  uint8_t n = 0;
  p[n++] = (uint8_t)(score * 255.0f);
  p[n++] = places;
  p[n++] = (tracker ? 1 : 0) | (separated ? 2 : 0);
  uint8_t ll = 0;
  while (label && label[ll] && ll < 16) ll++;
  p[n++] = ll;
  for (uint8_t i = 0; i < ll; i++) p[n++] = (uint8_t)label[i];
  ringWrite(R_ALERT, p, n);
}

// ============================ status ============================
void storeStatus(const StatusSnap& s) { snap = s; }

void publishStatus(const StatusSnap& s) {
  if (!statChr) return;
  uint8_t p[8 + 5 * 4 + 2 + 2];   // u8x8 + u32x5 + u16 dwell + u16 rsv = 32 bytes
  uint8_t n = 0;
  p[n++] = TB_FW_MAJOR;
  p[n++] = TB_FW_MINOR;
  p[n++] = curMode;
  p[n++] = dataSubscribed ? 1 : 0;
  p[n++] = tsynced ? 1 : 0;
  p[n++] = (uint8_t)(s.phase < 0 ? 0xFF : s.phase);
  p[n++] = s.placeCount;
  p[n++] = s.devCount;
  uint32_t heap = ESP.getFreeHeap();
  memcpy(p + n, &heap, 4); n += 4;
  memcpy(p + n, &dropCount, 4); n += 4;
  memcpy(p + n, &s.ble, 4); n += 4;
  memcpy(p + n, &s.wifi, 4); n += 4;
  memcpy(p + n, &s.cycle, 4); n += 4;
  memcpy(p + n, &dwell, 2); n += 2;
  uint16_t rsv = 0;
  memcpy(p + n, &rsv, 2); n += 2;
  statChr->notify(p, n);
}

}  // namespace clink
