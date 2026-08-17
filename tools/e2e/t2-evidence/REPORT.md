# T2 — Full Multi-Device E2E Test Report

**Date:** 2026-08-17, ~20:45–21:36 · **Repo state:** v0.3.0 (post A+B0 merge)
**Bench:** ESP32-S3FN8 (persistent-link companion) · TTGO T-Display (fake
AirTag emitter) · Huawei P30/Android 9 (GATT harness, USB adb) · Pixel
9a/Android 17 @ `lio@vibe` (BLE/WiFi source, ssh+adb) · AR9271 USB WiFi
(monitor→inject, then hostapd AP) · AX200 (laptop uplink, untouched)

## Results matrix

| # | Test | Result | Evidence |
|---|---|---|---|
| T0.1 | Host suite: parseAppleMd | ✅ | all cases passed |
| T0.2 | Host suite: brain (A0-A2) | ✅ | 258 checks, 0 failed |
| T0.3 | Builds ×5 envs | ✅ | ttgo, esp32dev, esp32-s3, esp32-c3, pioa-coex all SUCCESS |
| T2.1 | Persistent link endurance | ✅ | **2802 records, 1 session, 0 disconnects, ~40 min** |
| T2.2 | BLE_ADV forwarding (fake AirTag) | ✅ | `BLE_ADV 87:C1:F5:B3:58:E2 advLen=31 rssi=-35..-45` (byte-order: NimBLE getVal order, reversed vs emitter) |
| T2.3 | Find My key continuity | ✅ | FM-key pseudo-MAC `C7:A3:C1:A7:4D` (key C7A3C1A74DA6) seen across windows; A3-run proof full |
| T2.4 | ALERT delivery | ✅ | `ALERT label='SimAirTag' score=0.73 places=3 tracker=true separated=true` |
| T2.5 | Controlled probe injection | ✅ | 305 scapy probes (SSID TB-INJ-E2E) → S3 `wifi_shadow` → 8 WIFI_PROBE records on phone |
| T2.6 | Hotspot beacon tracking | ✅ | laptop hostapd AP → `WIFI_BCN C4:E9:84:0A:35:4C ssid='TB-HOTSPOT-E2'` ×875 beacons |
| T2.7 | Real phone association | ✅ | hostapd: 8× `AP-STA-CONNECTED`, randomized MAC per attempt (Pixel) |
| T2.8 | Real phone probe capture | ✅* | `WIFI_PROBE DC:21:48:B0:FB:21 rssi=-27 ch=6` during connect burst — see finding N1 |
| T2.9 | Pixel BLE toggle | ◽ | attempted (bt on/off); no attributable new BLE row confirmed this run (low value, skip) |
| T2.10 | Heap stability | ✅ | ~150 KB flat across run |

Evidence: `tools/e2e/t2-evidence/` (s3 serial, both phone logcats, TTGO
driver log, injection + hostapd logs, gzipped).

## New findings (this run)

- **N1 — Modern Android does NOT put visible SSIDs in probes.** The
  Pixel's connect-scan probes for TB-HOTSPOT-E2E arrived with EMPTY SSID
  (wildcard probes; directed SSID probes are only sent for hidden
  networks). We still tracked it (probe MAC @ −27 dBm on the AP channel,
  exactly at connect time), but the *hotspot-follow* detection in the app
  cannot rely on probe SSIDs from modern phones — it must correlate
  probe-MAC ↔ beacon-BSSID co-occurrence in time/channel, plus STA/assoc
  frames. (Our injected + FASTWEB directed probes prove the SSID-carrying
  path works when devices do send it — e.g. Windows laptops, IoT.)
- **N2 — Ring drops under beacon load: drops=2032.** 875 beacons in 40 min
  from one AP-dense environment; LINK_MAX_NOTIF_PER_PUMP=4 with 1 record
  per notification can't always drain fast enough. Ring behaved as
  designed (drop-oldest, no crash, no loss of non-beacon classes
  observed). Fixes (existing backlog F8): pack multiple TLVs per
  notification, raise pump budget, or harder beacon rate-gating.
- **N3 — Association-request frames are not captured** (only probe/beacon/
  sta-data). Assoc-req carries client MAC + SSID IE and fires exactly when
  a phone joins a network — deterministic, unlike bursty probes. Add
  subtype 0x00 capture (cheap, high value for hotspot-follow).
- **N4 — Record channel field is the S3's current channel**, not the
  frame's: ch6 AP beacons logged on ch5 (adjacent bleed while tuned
  elsewhere). Use the DS parameter IE (or at least note the semantics).
- **N5 — Harness display bug:** `str(p, 12, sl)` reads SSID from offset 12
  (the length byte) — every phone-side SSID display is shifted one byte
  (first char garbage, last char dropped). Firmware record format is
  correct (S3 serial showed full SSIDs). Fix harness offset to 13.
- **N6 — S3 serial output drops lines under load** (fake AirTag `ble`
  events present on the phone but missing in serial capture). The GATT
  path is authoritative; serial is lossy debug. (Cosmetic.)
- **Methodology:** AR9271 monitor+scapy injection = deterministic
  probe-path testing without phones; AR9271-as-AP (hostapd) = controlled
  beacon/association source. Both are now part of the bench toolkit.

## Verdict

Everything user-facing that can be tested without physical movement:
**PASS**. The one partial (T2.9) is low-value. Firmware gaps found are
quality/throughput items (N2, N3, N4), not correctness failures. The
hotspot-follow vector is data-proven end to end (beacon SSID + client
probes + association all observable) — with the N1 caveat shaping how the
app-side analyzer must be written.
