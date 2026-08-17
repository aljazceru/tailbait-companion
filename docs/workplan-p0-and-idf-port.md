# Workplan — P0 Firmware Fixes + ESP-IDF Port

Two tracks, deliberately ordered. Written 2026-08-17 after the live e2e
session; all evidence references are in `findings-and-improvements.md`.

- **Track A — P0 detection-core fixes** (F1–F4): done on the *current*
  Arduino build against the TTGO, because they are small, independent of
  the port, and testable with the existing rig (serial + phone harness)
  today. A3 additionally produces the fake-AirTag rig that becomes the
  port's regression test.
- **Track B — ESP-IDF port** of the S3FN8 build to unlock the persistent
  GATT link (proven feasible by `coex-spike/`).

Rule of thumb used for estimates: "1 unit" = one focused bench session
(~2–4 h). Track A ≈ 2 units. Track B ≈ 2–4 units depending on B0's outcome.

---

## Track A — P0 fixes (Arduino build, TTGO T-Display)

### A0 — F2: dead/recycled place slots corrupt devicePlaceCount
**Files:** `src/brain.cpp`
1. `devicePlaceCount()`: skip stats whose place slot is not
   `places[s.place].used` (also guard `s.place < MAX_PLACES`).
2. `findOrCreatePlace()` eviction path (slot recycle): before reusing a
   slot, sweep ALL devices and delete `PlaceStat` rows pointing at that
   slot id; if `curPlace == recycledSlot`, set `curPlace = -1`.
**Acceptance:** `wipe`, then run `sim tracker AABBCCDDEE11` 4× (each call
creates 3 unique fake places → 12 > MAX_PLACES=10 → forced eviction).
`devices` must show SimAirTag `places=3` (not inflated), `alerts` fires
with `places=3`, no double-counted ghosts in `places` listing.
**Est:** 0.5 u.

### A1 — F3: device-table eviction (silent drop → policy)
**Files:** `src/brain.cpp`
1. `findDevice(create)` when table full: pick eviction candidate =
   oldest `lastSeenMs` among devices that are NOT whitelisted, NOT
   `alerted`, and have `devicePlaceCount() <= 1` (prefer harmless
   one-placers). If no candidate qualifies, fall back to oldest
   `lastSeenMs` overall except whitelisted. Evict (zero the slot),
   then insert.
2. Counter `nEvicted++` + `jout` event `{"ev":"dev_evict",...}`; expose in
   `devices` console output header.
**Acceptance:** 30 min bench with live neighbors: `STATUS devs` saturates
near 48 but NEW wifi MACs keep appearing in `devices` afterwards (proof
that insertion still works post-saturation). SimAirTag never evicted
(alerted).
**Est:** 0.5 u.

### A2 — F1: place-churn stabilization (the false-positive killer)
**Files:** `src/brain.cpp` (`findOrCreatePlace`, `updatePlace` caller in
`radio_wifi.cpp`), `src/config.h`, `src/console.cpp`
Implement in this order, bench after each step:
1. **A2.1 Runtime threshold.** New serial cmd `placeSim <0..1>` → NVS
   (`PLACE_SIM_NEW` becomes runtime `placeSimNew`, default **0.35** now;
   0.90 remains available for bench). README updated.
2. **A2.2 Fingerprint hysteresis.** When building the top-8 AP list in
   `updatePlace()`: an AP that is in the *current place's* fingerprint
   stays in the new fingerprint unless it falls ≥10 dB below the weakest
   newcomer (prevents RSSI-jitter churn of membership).
3. **A2.3 New-place confirmation.** `findOrCreatePlace` returns a
   *pending* candidate (buffer + count), committed only when a second
   consecutive scan is also dissimilar (< threshold) from ALL committed
   places. Match against the *pending* candidate uses the same threshold.
   `simInject()` writes committed places directly (bypass, keeps one-shot
   sim behavior) — note this in code.
4. **A2.4 Top-AP merge guard.** Before committing a new place: if it
   shares its top AP with an existing place AND Jaccard ≥ 0.5 → merge
   into the existing place (fold visits, redirect device stats, drop
   candidate).
**Acceptance (bench, stationary desk ≥ 30 min):** zero `place_new` events
after the first; neighbor devices hold `places=1`; no stationary-neighbor
ALERTs (the session that produced `DA:4B… 0.53` etc. must not repeat).
**Acceptance (mobile):** one walk around the block → ≥1 new committed
place within ≤2 scan cycles of leaving. `sim tracker` still ALERTs.
**Risk note:** confirmation adds ~1 cycle (~22 s) to place creation —
fine for this use case; tunable later.
**Est:** 1 u.

### A3 — F4: Find My parse + BLE_ADV verification rig (fake AirTag)
**Files:** `src/radio_ble.cpp` (refactor), new `tools/fake-airtag/` sketch
(uploaded to the TTGO, which becomes the emitter), harness unchanged.
1. **A3.1 Refactor:** extract Apple manufacturer-data parsing from
   `ScanCallbacks::onResult` into pure fn
   `parseAppleMd(const uint8_t* md, size_t len, AppleParseResult&)`
   (`isTracker, separated, fmKey[5], useFmKey, type`) — radio path calls
   it; makes the fix testable without RF.
2. **A3.2 Fake AirTag sketch** (`tools/fake-airtag/`, NimBLE-Arduino
   advertiser on the TTGO):
   - manufacturer data: `4C 00 | 12 | 19 | <status> | <pubkey 6B> | pad…`
   - serial cmds: `sep on|off` (status 0x04/0x00), `rot` (new random
     pubkey + new MAC → simulates MAC rotation), `near|far` (adv interval
     / tx power knob optional).
3. **A3.3 Verify parse on the S3 (or TTGO second unit) running the
   companion:** `devices` shows label `AirTag/FM`, `SEP!` matching `sep`
   state, key = `FM:<pubkey-prefix>`; after `rot` the SAME device row
   persists (hits++, not a new device) — proves the corrected md[4]/md[5]
   offsets and fingerprint-key continuity across rotation.
4. **A3.4 Verify BLE_ADV forwarding:** carry mode + phone harness →
   `TB-E2E` logcat shows `BLE_ADV … advLen>0` records for the fake AirTag
   frames (closes the never-exercised forwarding path).
**Acceptance:** all four observations above captured in one bench run;
paste log excerpt into this file's appendix when done.
**Est:** 1 u.

**Track A exit:** all acceptances green → commit per item, tick F1–F4 in
`findings-and-improvements.md`, tag `v0.3.0`.

---

## Track B — ESP-IDF port (S3FN8) → persistent link

### B0 — Spike: Arduino-as-IDF-component with coex sdkconfig
**Goal:** find out whether we can keep the entire codebase (Arduino
String/Serial/Adafruit/NimBLE-Arduino) and ONLY fix the build, by
compiling Arduino as an ESP-IDF component (pioarduino /
arduino-esp32-as-component) with `CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`.
The precompiled coex/bt blobs assert *at runtime* when the app sdkconfig
lacks coex — with our sdkconfig they plausibly link fine (pure-IDF proof:
`coex-spike/`). Not guaranteed → timebox.
**Steps:** new env (pioarduino platform route or idf component route —
whichever builds first), `sdkconfig.defaults` from `coex-spike/`, flash
S3FN8, run the 10-min bench (both stacks up, phone harness connects while
sniffer counts).
**Decision gate:** PASS → B1–B4 collapse into "keep Arduino env + new
sdkconfig" (~0.5 u total), jump to B5. FAIL → full port B1–B4.
**Est:** 0.5 u (hard timebox 2 h).

### B1 — Project restructure to ESP-IDF (if B0 fails)
**Files:** all `src/*`, new `CMakeLists.txt`, new `src/compat.h`
1. PlatformIO `framework = espidf` env `esp32-s3-idf` (keep arduino envs
   as fallback/TTGO). `ui.cpp` already compiles to stubs without
   `HAS_DISPLAY` — keep as-is (S3 build has no display).
2. `src/compat.h` shims: `millis()` → `(esp_timer_get_time()/1000)`,
   `delay()` → `vTaskDelay`, `Serial.print*` → stdout/`printf`.
3. **String eradication (biggest mechanical chunk, 42 `jout` sites):**
   replace Arduino `String` concatenation with `snprintf` into a stack
   buffer + `jout(const char*)`. Do file-by-file; capture the current
   serial JSON output as a golden log first and diff after (catches
   format regressions).
4. `CompatPrefs`: thin wrapper over `nvs_flash.h` implementing exactly
   the `Preferences` methods we use (`begin/end/getUChar/putUChar/
   getUShort/putUShort/getBytesLength/getBytes/putBytes`), same call
   sites unchanged.
5. `main.cpp`: `setup()/loop()` → `app_main()` spawning a `main_task`
   with the same phase state machine.
6. `radio_wifi.cpp`: 19 `esp_wifi` calls are IDF-native — unchanged.
   `RateGate`, `portMUX` — unchanged.
**Est:** 1 u.

### B2 — NimBLE-Arduino → esp-nimble-cpp
**Files:** `src/link.cpp`, `src/radio_ble.cpp` (39 API refs)
Same author/major version (2.x) as NimBLE-Arduino → API nearly identical
(`NimBLEDevice/Server/Service/Characteristic/Scan*`). Expected deltas:
include paths, scan-callback signature details, advertising API names.
Add via IDF component manager. Logic unchanged.
**Est:** 0.5 u.

### B3 — sdkconfig + partitions
1. `sdkconfig.defaults` = proven spike list (coex, BLE-only NimBLE,
   bonds NVS-persist, HZ=1000, stack sizes) + `CONFIG_ESPTOOLPY_FLASHSIZE_8MB`,
   QIO/80 MHz (S3FN8 embedded flash).
2. Partition CSV for 8MB (two ~1.5 MB app slots + OTA data + NVS 0x6000
   like spike; factory at 0x10000).
3. Note in README: first IDF flash changes flash layout → NVS wiped
   (whitelist/bonds) — expected one-time re-pair.
**Est:** 0.25 u.

### B4 — Enable persistent link
`-DTB_PERSISTENT_LINK=1` (guard blocks already exist in `main.cpp`:
stack-up once at boot, WiFi never torn down, phase scheduler stops only
the client scan during sniff phases). Phone harness unchanged — it just
stops seeing periodic disconnects.
**Est:** 0.25 u.

### B5 — Validation matrix (port exit criteria)
1. **Stability:** 30-min run, no abort, heap flat (STATUS), no
   `link_down` during sniff/place phases.
2. **Link:** harness stays connected the whole run; records flow
   continuously, incl. `BLE_ADV` from the A3 fake AirTag; `sim tracker`
   → ALERT delivered while sniffer active.
3. **Regression:** A0–A3 acceptance suite re-run on the IDF build (the
   fixes live in brain/radio_wifi which port unchanged).
4. **Soak:** 24 h unattended, log STATUS cadence (heap/drops/evictions/
   cycles) — feeds P3 soak item.
5. **Rollback path:** arduino windowed envs remain buildable; tag
   `v0.4.0` when green.
**Est:** 0.5 u + soak wall-time.

---

## Sequencing

1. **A0 → A1 → A2 → A3** (each independently landable; A2 depends on
   nothing, A3's rig is reused later).
2. **B0 spike** (cheap, decides B scope).
3. B1–B4 (or collapsed variant) → **B5**.
4. Post-port: A-suite regression on IDF build, tag, update
   `findings-and-improvements.md` (F5 → resolved) and deep-dive doc §13.

## Risk register

| Risk | Mitigation |
|---|---|
| esp-nimble-cpp API drift vs NimBLE-Arduino 2.5.1 | pin matching major; small shims; link/radio_ble are the only touchpoints (39 refs) |
| String removal breaks JSON event format | golden-log capture before migration, diff after |
| Place confirmation delays alerts (~22 s) | only affects NEW place creation; acceptable; tunable |
| B0 route ambiguity (pioarduino vs idf-component) | 2 h timebox; abort → full port, no sunk cost |
| Coex throughput loss while link busy | dwell sweep on IDF build after B5 (P3 catch-rate item); dwell already runtime-tunable |
| NVS wipe on layout change loses whitelist/bonds | one-time, documented; users re-pair |
| Device-table eviction evicts something useful | policy keeps whitelisted/alerted; evictions logged + counted; soak observation |

## Estimate summary

| Item | Units | Output |
|---|---|---|
| A0+A1 | 1 | correct counts, no silent drops |
| A2 | 1 | no stationary false positives (live-proven failure mode gone) |
| A3 | 1 | Find My fix verified + reusable test rig + BLE_ADV path closed |
| B0 | 0.5 | decision: cheap fix vs full port |
| B1–B4 | 1–2 | persistent-link S3 build |
| B5 | 0.5 (+soak) | validated, tagged |
| **Total** | **~5–6 u** | |
