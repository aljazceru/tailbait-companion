#include "radio_wifi.h"
#include "config.h"
#include "brain.h"
#include "link.h"
#include "util.h"
#include <esp_wifi.h>
#include "esp_wifi_types.h"

namespace wifi {

static bool wifiUp = false;       // driver initialized + started
static bool promisc = false;
static uint8_t curChannel = 0;    // channel the radio is listening on

// per-MAC stream throttles for link records
static RateGate probeGate(GATE_PROBE_MS, 64);
static RateGate staGate(GATE_STA_MS, 64);
static RateGate beaconGate(GATE_BEACON_MS, 32);
static RateGate assocGate(GATE_ASSOC_MS, 32);

static void wifiBegin() {
  if (wifiUp) return;
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_wifi_init(&cfg);
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_wifi_set_mode(WIFI_MODE_STA);
  esp_wifi_set_ps(WIFI_PS_NONE);   // promiscuous RX wants modem sleep off
  esp_wifi_start();
  wifiUp = true;
}

void ensureStarted() { wifiBegin(); }

// Classic ESP32 coexistence: WiFi and NimBLE cannot run simultaneously with
// the prebuilt core libs (coex_core_enable asserts in both enable orders).
// The scheduler therefore fully tears the WiFi driver down before the BLE
// window opens (v0 semantics) — stop() must deinit, not just idle.
void stop() {
  if (!wifiUp) return;
  if (promisc) { esp_wifi_set_promiscuous(false); promisc = false; }
  esp_wifi_stop();
  esp_wifi_deinit();
  wifiUp = false;
}

// ---- frame classification helpers ----
// 802.11 header: FC(2) Dur(2) A1(6) A2(6)=tx A3(6) Seq(2) => 24 bytes.
// probe request: IE area starts at f+24 (no fixed fields)
// beacon: fixed params tsf(8)+interval(2)+cap(2)=12 => IE area at f+36
static void handleSsidShadow(const uint8_t* tx, int8_t rssi, const uint8_t* ssid, uint8_t sl) {
  // directed probe SSID => shadow identity (survives MAC rotation)
  uint16_t h = hashBuf(ssid, sl);
  uint8_t key[7] = { (uint8_t)(h >> 8), (uint8_t)h, 'S', 'H', 'D', 'W', K_WIFI_SHADOW };
  char ssidS[17] = {};
  memcpy(ssidS, ssid, sl);
  char lbl[17]; snprintf(lbl, sizeof(lbl), "w:%.14s", ssidS);
  recordSighting(key, lbl, rssi, curPlace, false, false, false, K_WIFI_SHADOW);
  nWifiSeen++;
  jout("{\"ev\":\"wifi_shadow\",\"ssid\":\"" + String(ssidS) +
       "\",\"rssi\":" + String(rssi) + "}");
}

static void recordSta(const uint8_t* tx, int8_t rssi, uint8_t ch) {
  uint8_t key[7]; memcpy(key, tx, 6); key[6] = K_WIFI_STA;
  bool randMac = tx[0] & 0x40;   // locally-administered bit
  char macS[18]; hexMac(tx, macS, sizeof(macS));
  recordSighting(key, macS, rssi, curPlace, false, false, randMac, K_WIFI_STA);
  nWifiSeen++;
  if (nWifiSeen % 16 == 1)
    jout("{\"ev\":\"wifi\",\"mac\":\"" + String(macS) + "\",\"rssi\":" + String(rssi) +
         (randMac ? ",\"randmac\":true" : "") + "}");
  if (staGate.allow(tx, millis())) clink::emitWifiSta(tx, rssi, ch);
}

// promiscuous callback (WiFi task context — keep it tight)
static void snifferCb(void* buf, wifi_promiscuous_pkt_type_t /*type*/) {
  const wifi_promiscuous_pkt_t* pkt = (const wifi_promiscuous_pkt_t*)buf;
  const uint8_t* f = pkt->payload;
  uint16_t flen = pkt->rx_ctrl.sig_len;
  if (flen < 26 || flen > 600) return;
  uint8_t fcType = (f[0] & 0x0C) >> 2;
  uint8_t fcSub  = (f[0] & 0xF0) >> 4;
  uint8_t toDS = f[1] & 0x01, fromDS = f[1] & 0x02;
  const uint8_t* tx = f + 10;                       // addr2 = transmitter
  int8_t rssi = (int8_t)pkt->rx_ctrl.rssi;
  uint32_t now = millis();

  bool isProbe  = (fcType == 0 && fcSub == 4);
  bool isBeacon = (fcType == 0 && fcSub == 8);
  bool isAssoc  = (fcType == 0 && (fcSub == 0 || fcSub == 1));  // (re)assoc req
  bool isStaData = (fcType == 2 && toDS && !fromDS);  // client -> AP
  if (!isProbe && !isBeacon && !isAssoc && !isStaData) return;

  // N4: frame's TRUE channel from the DS Parameter IE when present;
  // fall back to the current hop channel (adjacent bleed arrives tuned elsewhere)
  const uint8_t* ies = nullptr;
  uint16_t iesLen = 0;
  if (isProbe)      { ies = f + 24; iesLen = flen - 24; }
  else if (isBeacon){ if (flen < 36) return; ies = f + 36; iesLen = flen - 36; }
  else if (isAssoc) { uint16_t off = (fcSub == 1) ? 34 : 28;  // reassoc: +6B current-AP
                      if (flen <= off) return; ies = f + off; iesLen = flen - off; }
  uint8_t ch = ies ? findDsChannelIe(ies, iesLen, curChannel) : curChannel;

  if (isAssoc) {
    // F12/N3: deterministic join event — client MAC + the SSID it joins.
    // Modern Android probes carry empty SSIDs for visible networks (N1),
    // so assoc-req is the reliable "phone joined hotspot X" signal.
    uint8_t sl = 0;
    const uint8_t* ssid = findSsidIe(ies, iesLen, sl);
    recordSta(tx, rssi, ch);   // strong presence signal for local places too
    if (assocGate.allow(tx, now))
      clink::emitWifiAssoc(tx, rssi, ch, (ssid && sl) ? ssid : nullptr,
                           (ssid && sl) ? sl : 0);
    return;
  }

  if (isProbe) {
    // proper IE iteration (SSID need not be the first IE)
    uint8_t sl = 0;
    const uint8_t* ssid = findSsidIe(ies, iesLen, sl);
    if (ssid && sl > 0 && sl <= 16) {
      handleSsidShadow(tx, rssi, ssid, sl);
    } else {
      recordSta(tx, rssi, ch);   // wildcard/undirected probe -> plain MAC trail
    }
    if (probeGate.allow(tx, now))
      clink::emitWifiProbe(tx, rssi, ch, (ssid && sl) ? ssid : nullptr,
                          (ssid && sl) ? sl : 0);
    return;
  }

  if (isBeacon) {
    // stream beacons to phone (hotspot-follow + wardriving); not tracked locally
    // (stationary APs would flood the device table; place fingerprints cover them)
    uint8_t sl = 0;
    const uint8_t* ssid = findSsidIe(ies, iesLen, sl);
    // capability info lives just before the IE area (f+34..35); privacy bit
    // 0x0010 = encrypted network — wardriving metadata for the phone DB
    uint16_t caps = ((uint16_t)f[35] << 8) | f[34];
    uint8_t bflags = (caps & 0x0010) ? 1 : 0;   // b0: privacy/encrypted
    if (beaconGate.allow(tx, now))
      clink::emitWifiBeacon(tx, rssi, ch,
                            (ssid && sl && sl <= 32) ? ssid : nullptr,
                            (ssid && sl) ? sl : 0, bflags);
    return;
  }

  recordSta(tx, rssi, ch);
}

void sniff(uint32_t durMs) {
  wifiBegin();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_promiscuous_rx_cb(&snifferCb);
  wifi_promiscuous_filter_t filt = {};
  filt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
  esp_wifi_set_promiscuous_filter(&filt);
  promisc = true;
  uint32_t t0 = millis();
  size_t ci = 0;
  while (millis() - t0 < durMs) {
    uint8_t ch = SNIFF_CHANNELS[ci % SNIFF_CH_N];
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    curChannel = ch;
    ci++;
    uint32_t dEnd = millis() + clink::dwellMs();
    while (millis() < dEnd) {
      clink::pump();   // N2/F13: drain the ring DURING the blocking sniff —
      delay(5);        // otherwise the link starves for the whole 8 s phase
    }
  }
  esp_wifi_set_promiscuous(false);
  promisc = false;
}

// ---- AP scan -> place fingerprint ----
void updatePlace() {
  wifiBegin();
  wifi_scan_config_t sc = {};
  sc.scan_time.active.min = 0;
  sc.scan_time.active.max = 0;
  sc.scan_time.passive = 120;                // ms per channel
  esp_err_t err = esp_wifi_scan_start(&sc, true);   // blocking
  if (err != ESP_OK) { jout("{\"ev\":\"scan_err\",\"code\":" + String(err) + "}"); return; }
  uint16_t n = 0;
  esp_wifi_scan_get_ap_num(&n);
  if (!n) return;
  static wifi_ap_record_t recs[20];
  uint16_t got = n < 20 ? n : 20;
  esp_wifi_scan_get_ap_records(&got, recs);
  esp_wifi_clear_ap_list();

  // insertion-sort top-8 by RSSI into fingerprint
  uint8_t fm[MAX_FP_APS][6];
  int8_t  fr[MAX_FP_APS];
  uint8_t fn = 0;
  for (uint16_t i = 0; i < got; i++) {
    int8_t r = recs[i].rssi;
    if (fn < MAX_FP_APS) {
      memcpy(fm[fn], recs[i].bssid, 6); fr[fn] = r; fn++;
      for (int8_t k = fn - 1; k > 0 && fr[k] > fr[k - 1]; k--) {
        uint8_t tm[6]; memcpy(tm, fm[k], 6); memcpy(fm[k], fm[k-1], 6); memcpy(fm[k-1], tm, 6);
        int8_t tr = fr[k]; fr[k] = fr[k-1]; fr[k-1] = tr;
      }
    } else if (r > fr[MAX_FP_APS - 1]) {
      memcpy(fm[MAX_FP_APS - 1], recs[i].bssid, 6); fr[MAX_FP_APS - 1] = r;
      for (int8_t k = MAX_FP_APS - 1; k > 0 && fr[k] > fr[k - 1]; k--) {
        uint8_t tm[6]; memcpy(tm, fm[k], 6); memcpy(fm[k], fm[k-1], 6); memcpy(fm[k-1], tm, 6);
        int8_t tr = fr[k]; fr[k] = fr[k-1]; fr[k-1] = tr;
      }
    }
  }
  // A2.2 fingerprint hysteresis: an AP that is in the CURRENT place's
  // fingerprint stays in the new one unless it scans >= PLACE_HYST_DB
  // below the weakest member — RSSI jitter can no longer churn membership.
  // (APs absent from this scan have no evidence and are not held.)
  if (curPlace >= 0 && curPlace < (int8_t)MAX_PLACES && places[curPlace].used) {
    const Place& cp = places[curPlace];
    for (uint8_t h = 0; h < cp.nAps; h++) {
      int8_t hr = INT8_MIN;
      for (uint16_t i = 0; i < got; i++)
        if (macEq(recs[i].bssid, cp.macs[h])) { hr = recs[i].rssi; break; }
      if (hr == INT8_MIN) continue;            // not seen this scan
      bool listed = false;
      for (uint8_t i = 0; i < fn; i++)
        if (macEq(fm[i], cp.macs[h])) { listed = true; break; }
      if (listed) continue;
      if (hr < fr[fn - 1] - PLACE_HYST_DB) continue;  // fell too far
      if (fn < MAX_FP_APS) fn++;               // room: append at the tail
      // full: incumbent displaces the weakest member, then re-sort
      memcpy(fm[fn - 1], cp.macs[h], 6);
      fr[fn - 1] = hr;
      for (int8_t k = fn - 1; k > 0 && fr[k] > fr[k - 1]; k--) {
        uint8_t tm[6]; memcpy(tm, fm[k], 6); memcpy(fm[k], fm[k-1], 6); memcpy(fm[k-1], tm, 6);
        int8_t tr = fr[k]; fr[k] = fr[k-1]; fr[k-1] = tr;
      }
    }
  }
  if (fn < 2) return;                        // not enough context
  int8_t p = findOrCreatePlace(fm, fr, fn);
  if (p == PLACE_PENDING) {
    // A2.3: candidate awaits a confirming scan; keep attributing
    // sightings to the last confirmed place meanwhile (~1 cycle cost).
    jout("{\"ev\":\"place_pending\",\"aps\":" + String(fn) + "}");
    return;
  }
  if (p == curPlace) {
    places[p].lastMs = millis();
    places[p].visits++;
  }
  curPlace = p;
  jout("{\"ev\":\"place\",\"id\":" + String(curPlace) + ",\"aps\":" + String(fn) + "}");
}

}  // namespace wifi
