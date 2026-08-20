# E2E Findings & Improvement Backlog

> **2026-08-17 update — Track A + B0 executed via parallel agents (see
> docs/reports/). Status:** F1 ✅ fixed (runtime placeSim default 0.35,
> hysteresis, 2-scan confirm, merge guard; host-tested 258 checks;
> stationary/mobile bench pending long-run) · F2 ✅ fixed+verified on hw ·
> F3 ✅ fixed (policy + evict events) · F4 ✅ verified via fake-AirTag rig
> (parse offsets, key continuity across MAC rotation, SEP toggle, BLE_ADV
> forwarding 371 records) + discovered the 12ms-vs-12s scan bug (NimBLE
> start() unit) · F5 ✅ RESOLVED differently than written: pioarduino
> (Arduino 3.3.11 / IDF 5.5.5) gives working coexistence with ZERO source
> changes — persistent link live-proven (B0 PASS; prior 'libs lack coex
> sdkconfig' diagnosis was wrong, it was a 2.0.x/IDF-4.4-era runtime
> behavior). B1-B4 collapsed; remaining: B5 (30-min+soak, 24 h) and the
> A2 stationary/mobile field runs.

Evidence from the live session of 2025-08-17 (TTGO T-Display classic ESP32,
Huawei P30 / Android 9, harness APK `tb-e2e-harness` (bench repo, local)). Ordered by priority.

## P0 — correctness of the detection core (false positives, live-observed)

### F1. Place churn creates false multi-place alerts ★ worst issue
**Evidence:** board stationary on a desk; the SAME top AP
(`D6:92:5E:B2:0C:7D`) produced `place_new` ids 0, 5, 6, 8, 9 within ~20
cycles. Three stationary neighbor devices then alerted:
`DA:4B:… places=4 score=0.53`, `BA:9E:… places=3 score=0.50`,
`E6:54:… places=4 score=0.60`.
**Cause:** Jaccard over top-8-by-RSSI AP sets is unstable — 2.4 GHz APs
drift in/out of the top 8, pushing similarity below `PLACE_SIM_NEW=0.90`
while the board hasn't moved.
**Fixes:**
- RSSI-weighted / top-N-stable fingerprint (hysteresis: keep an AP in the
  fingerprint until it drops k dB below replacement threshold).
- New-place confirmation: require the candidate to stay dissimilar for 2
  consecutive scans before committing.
- Place merge pass: if the newest place's top AP equals an existing
  place's top AP and Jaccard ≥ 0.5, merge instead of create.
- Raise place-table capacity + age-out instead of LRU-8-slot thrash.
- Ship `PLACE_SIM_NEW≈0.35` as the mobile default (already documented).

### F2. devicePlaceCount counts dead/recycled place slots
`brain.cpp:126` marks `seen[s.place]` without checking `places[p].used`.
Evicted slots are recycled into *different* places, so stale device stats
merge two physical locations into one count (inflates or corrupts both
counts and movement ratios).
**Fix:** count only stats whose `places[s.place].used` is true; when a
place is evicted, sweep device stats and kill PlaceStats rows pointing at it.

### F3. Full device table silently drops all new devices
`findDevice(create)` returns nullptr at 48/48 — recordSighting no-ops.
Live run hit 42/48 in ~10 minutes. No eviction policy exists.
**Fix:** LRU eviction preferring single-place, low-hit, non-tracker
devices; evict-then-insert; log the eviction.

### F4. Find My offset fix is unverified against a real AirTag
The md[4]/md[5..] correction is byte-reasoned and matches
`ManufacturerDataParser.kt`, but only `sim` (which bypasses the parser)
has exercised it. Same for the BLE_ADV forwarding path (no neighbor
advertised during our windows; `ble=1` total).
**Fix:** bench session with a real AirTag (or captured Find My adv
replayed over a second ESP32/`esp32-bt` transmitter); assert label,
`separated` flag and fingerprint stability across a rotation.

## P1 — architecture (removes the biggest structural limit)

### F5. Windowed link is forced by the Arduino libs — S3FN8 verified, verdict in
Live proof: both init orders assert in `coex_core_enable` with NimBLE on
**classic ESP32 AND S3FN8** — the Arduino core's prebuilt libs ship without
the coexistence sdkconfig on every target. **BUT the S3FN8 silicon is fine:**
the `coex-spike/` ESP-IDF 5.5.3 build (`CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`)
ran WiFi promiscuous + NimBLE GATT simultaneously for 170+ s, heap flat,
with the phone harness holding a live connection (scan→connect→MTU 247)
while the sniffer kept capturing frames.
**Decision:** the companion should move to the **S3FN8 + ESP-IDF build** for
the persistent link. Migration scope: swap Arduino APIs for IDF
(Serial/millis/Preferences) and NimBLE-Arduino for the IDF NimBLE host;
modules are already plain C++. Until then both boards run windowed (works,
harness-verified). Classic-ESP32 TTGO stays useful as the display/sentinel
unit.

### F6. Mode-aware scheduling
Carry mode doesn't need `PH_PLACE` at all (phone GPS is the location
authority; local places only fed the churn problem above). Skip it in
carry → cycle drops ~22 s→~20 s, less churn, more link uptime. In
sentinel mode keep places (with F1 fixes).

### F7. Port the harness into the real app
The harness is now the reference client. Implement in `tailbait/`:
`CompanionLinkManager` (rescan+direct-connect per window until F5),
TLV ingest, DB v12 (`radio`, `ssid`, `source`, `observer_id`,
`companion_devices`), Settings→Companion screen, map/device badges,
`HOTSPOT_FOLLOW` analyzer. Deep-dive doc §6.3 has the file map.

## P2 — protocol & robustness

### F8. Record sequence numbers + per-record tsync era
- u8 seq per record (or u16 in STATUS + per-record u8 offset) so the
  phone can detect loss/duplication across reconnect flushes (notify has
  no ack; a disconnect between notify and ring-pop can re-deliver).
- Records stamped pre-sync carry device-millis; phone currently can't
  distinguish era from the record alone. Add a flag bit or a sync-era
  counter bumped on each SET_TIME.
- Pack multiple TLVs per notification (currently 1) to survive
  beacon-dense environments within LINK_MAX_NOTIF_PER_PUMP.

### F9. Bond enforcement
NimBLE 2.5 dropped per-characteristic permissions; bonding is requested
but nothing rejects a non-bonded central. In `onSubscribe`/`onWrite`,
check `connInfo.isBonded()` (NimBLE 2.5 API) — refuse data/ctrl from
strangers; optionally RSSI-gate first pairing + require the BOOT button
held (we already have the button) to open a pairing window.

### F10. Persistence for sentinel backlogs
Ring is RAM-only: power loss loses everything. LittleFS append-log with
seq + CRC, checkpoint on clean shutdown, drain-to-phone on connect.
Required before sentinel mode is actually useful unattended.

### F11. Phone-side connect hygiene (observed)
First connect hit GATT 133 (classic Android). Harness retries via
rescan; the app should do: `refresh()` on 133, exponential backoff,
bounded scan bursts (~5 s) instead of 30 s waits, and a "companion lost
> N windows" notification.

## P3 — quality, power, data

- **Soak test:** 24 h run logging heap (STATUS has it), drops, NVS
  writes, table churn; catch leaks and fragmentation trends.
- **Catch-rate measurement:** dwell sweep (100/200/300/500 ms) counting
  unique STA MACs per cycle; then hop-set prioritization — order channels
  by AP density from the last `updatePlace` scan instead of fixed 1–13.
- **Battery:** TTGO v1.1 has an IP5306 fuel gauge on I2C (0x75) — read
  charge % into the STATUS reserved u16; sentinel deep-sleep duty cycling
  (wake per cycle) for battery operation.
- **Commit the test tooling:** the e2e scripts live in /tmp — move
  `esp_console.py`/`esp_monitor.py` + harness pointer into
  `tools/` so the run is repeatable (`make e2e`).
- **Alert dedup on phone:** ESP re-alerts on score delta ≥ 0.1 (by
  design); app should correlate by fingerprint, not label.

## 24h soak verdict (2026-08-18, full report: tools/e2e/soak/SOAK_VERDICT.md)

**PASS.** 3,502 cycles, 0 crashes, heap flat to the byte, 89,375 records
at 0.016% drop rate, persistent link held (1 self-recovered blip in 22.8 h),
2 places/23 h stationary with 0 false alerts (pre-fix: 5 places/30 min),
46 real assoc events captured overnight. B5 closed.

New: **F15 (P1)** device-table thrash in FM-dense envs — 24k evictions/23 h;
fix = MAX_DEVICES 48→256 on S3 + eviction protection for fingerprinted rows
(carry mode low impact — phone DB authoritative; sentinel mode high impact).
**F16 (P3)** one BLE supervision blip/23 h, self-recovered. **F13r (P3)**
pace initial flush after resubscribe.

---
*Execution plan for F1–F5: see `workplan-p0-and-idf-port.md` (Track A = P0
fixes on the Arduino build, Track B = IDF port for the persistent link,
B0 decides the cheap vs full route).*

## T2 full-matrix run additions (2026-08-17, see tools/e2e/t2-evidence/REPORT.md)

X- N1–N6 RESOLVED (2026-08-17, verified live): F12 assoc-req capture —
  synthetic (400 frames, ssid='TB-ASSOC-TEST' ch=6) AND live Pixel 9a
  (`WIFI_ASSOC 1A:90:B6:E8:68:09 ch=6 ssid='TB-HOTSPOT-E2E'`); F13 record
  packing + pump-during-sniff — drops 2032→6; F14 DS-IE channel — beacons
  now log true ch=6; harness SSID offset fixed (12→13); UART TX buffer
  4096; N1 documented in README for the app-side analyzer (correlate
  probe-MAC↔beacon co-occurrence; assoc-req is the deterministic join
  event).
