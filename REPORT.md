# B0 — Arduino-as-IDF-component coexistence spike: REPORT

**Track B0** of `docs/workplan-p0-and-idf-port.md`. Question: can the
tailbait-companion Arduino codebase keep the Arduino framework
(Serial/String/NimBLE-Arduino/Adafruit) while getting working WiFi+BT
coexistence, by building Arduino as an ESP-IDF component with
`CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`?

## Verdict: **PASS** (hardware-proven on the S3FN8, phone harness live)

The cheapest possible variant of the idea worked: **no IDF-component build
was even required.** Switching to the pioarduino platform (Arduino core
**3.3.11**, whose prebuilt libs are **ESP-IDF 5.5.5-based**) makes both
stacks run simultaneously with **zero source changes** — the stock
`src/*.cpp` compiles as-is, `TB_PERSISTENT_LINK=1` passed via build flag.

## Root cause of the old aborts (corrected diagnosis)

The prior F5 finding said "Arduino core prebuilt libs ship without the
coexistence sdkconfig on every target". That diagnosis was **wrong for the
libs and wrong about the mechanism**:

- Even the old 2.0.x prebuilt libs' `tools/sdk/esp32*/sdkconfig` contain
  `CONFIG_SW_COEXIST_ENABLE=y` (verified in
  `~/.platformio/packages/framework-arduinoespressif32{,@3.20014.231204}`).
- In IDF 5.5, `CONFIG_ESP_COEX_SW_COEXIST_ENABLE` is `default y` whenever
  WiFi+BT are both enabled (see `components/esp_coex/Kconfig` in IDF 5.5.3),
  and the Arduino 3.3.11 libs' `esp32s3/sdkconfig` has it set (verified in
  `framework-arduinoespressif32-libs`).
- Whatever combination made core 2.0.x abort in `coex_core_enable` (IDF 4.4
  era), it does not reproduce on core 3.3.11 / IDF 5.5.5: both init orders
  now come up and stay up. (The empirical result is what matters here; the
  2.0.x-era abort mechanism was not re-debugged — B0 only needed a route
  that runs.)

## Route taken (route 1 of the brief): pioarduino platform, `framework=arduino`

New env **`[env:esp32-s3-pioa-coex]`** in `platformio.ini` (marked
experimental):

```ini
[env:esp32-s3-pioa-coex]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/55.03.311/platform-espressif32.zip
framework = arduino
board = esp32-s3-devkitc-1
board_build.flash_mode = qio
board_upload.flash_size = 8MB
board_build.partitions = default_8MB.csv
build_flags = ${env.build_flags} -DTB_PERSISTENT_LINK=1
lib_deps = ${env.lib_deps}          ; NimBLE-Arduino 2.5.1
```

Route 2 (`framework = arduino, espidf`, Arduino compiled as a real IDF
component with app-side sdkconfig) was also plumbed in parallel (env
`esp32-s3-idf-coex`, root `CMakeLists.txt`, `src/CMakeLists.txt`,
`sdkconfig.defaults`) but was **not needed** for PASS; it remains in the
tree as the escape hatch if prebuilt-lib config limits ever bite (it gives
full sdkconfig control).

## Build summary

- pioarduino platform 55.03.311 → Arduino core 3.3.11 (espressif release
  tarball) + `framework-arduinoespressif32-libs @ 5.5.5+sha.b774170ff46`,
  xtensa toolchain 14.2.0 (20260121).
- NimBLE-Arduino **2.5.1** compiles unchanged against core 3.3.11; no
  Arduino-3 API patches were needed (codebase uses Serial/String/
  Preferences/esp_wifi only — no analogWrite, no WiFi events).
- Flash: 916,564 B / 3,342,336 B app partition (27.4%), RAM 20.4%.
- `sdkconfig.defaults.b0` documents the config story (inert for this env —
  prebuilt libs already carry coex; it is the starting point if the mixed
  `esp32-s3-idf-coex` env is promoted).
- Note: PIO 6.1.19 + shared `~/.platformio` cache raced with unrelated
  concurrent builds (transient `TypeError` at `arduino.py:534` when the
  `framework-arduinoespressif32` package is swapped mid-run). Building with
  `PLATFORMIO_CORE_DIR=/home/user/.pio-b0-core` (isolated cache) is stable.

## Runtime evidence (live run, 2026-08-17 ~19:31–19:51 CEST)

- Boot with `TB_PERSISTENT_LINK=1` (WiFi driver up first, NimBLE second at
  `clink::stackUp()`): **no `coex_core_enable` abort** — the exact call
  path that killed every 2.0.x attempt.
- Serial: `boot` (link:persistent), `place_new`, `ble_start`,
  `{"ev":"ble","id":"AirTag/FM",...}` (real nearby Find-My device seen
  during the BLE phase), continuous `wifi` records during promiscuous
  sniff phases, `link_connect` / `link_subscribe on:1` / `link_mtu 247`.
  **37 full phase cycles (BLE→sniff→place→analyze) in the ~19-min run**,
  heartbeats/status throughout, heap flat (~150 KB free in STATUS).
- Phone harness (`adb am start -n com.tailbait.e2e/.MainActivity`):
  - `CONNECTED (status=0) session#2` at 19:34:21, **no further
    DISCONNECTED for the remaining ~17 min** (session #1 lasted ~50 ms
    while racing boot; device logged `link_disconnect reason 531`).
  - `STATUS ... subscribed=1` continuous; **18+ sniff-phase observations
    (phase=2) while subscribed=1** (4 at 19:36, 18 at 19:41, more after);
    `REPORT records=230+` per interval with beacon/sta/probe counters
    climbing (wifi=240 by 19:41) — promiscuous records streamed over the
    live GATT link, incl. 3 alert deliveries.
- Run ended when the A3 fake-AirTag rig reclaimed the board (~19:52), not
  due to any firmware failure.
- Minor noise: `E wifi:failed to post WiFi event=43 ret=259` ~3 Hz during
  sniff phases (esp_event post rejected; cosmetic — frames still captured
  and forwarded). Worth a follow-up ticket, not a blocker.

## Persistent-link enablement (what changed)

- `TB_PERSISTENT_LINK=1` via env `build_flags` only — the guards already in
  `src/main.cpp`/`config.h` do the rest (stack-up once at boot, WiFi never
  torn down, only the BLE client scan stops between phases). **`src/` was
  not modified.**
- Partition table changed (`no_ota.csv` 4 MB layout → `default_8MB.csv`),
  so the first flash re-writes the partition table: NVS whitelist/places
  from the old layout are not carried over (one-time, same caveat as the
  planned B3). Fresh `place_new` was observed on first boot, as expected.
- Preferences/`tailbait` namespace otherwise behaves normally on core 3.x.

## Implications

- **B1–B4 collapse** exactly as the workplan's decision gate hoped: keep
  the Arduino env + new platform + sdkconfig(partitions) — ~0.5 u total.
  Jump to **B5** (validation matrix: 30-min stability, regression suite,
  24 h soak).
- The old F5 text in `docs/findings-and-improvements.md` ("libs ship
  without the coexistence sdkconfig on every target") should be corrected;
  the real story is "core 2.0.x/IDF-4.4 prebuilts abort; core 3.3.11/
  IDF-5.5.5 prebuilts coexist".
- `esp32-s3-pioa-coex` (or a cleaned-up successor) becomes the S3 env;
  classic-ESP32/TTGO windowed envs are unaffected.

## Remaining risks / follow-ups

1. The `wifi:failed to post WiFi event=43 ret=259` spam — identify event 43
   and silence (likely needs a default WiFi event handler or loop hook).
2. Early-session disconnect (reason 531) when the phone connects during
   boot place-fingerprinting — harness-side backoff or accepting as noise.
3. Prebuilt-lib config is fixed by espressif: if a knob is ever needed that
   the prebuilts lack, promote the mixed `esp32-s3-idf-coex` env (route 2,
  already plumbed) — full sdkconfig control, same sources.
4. NimBLE-Arduino 2.5.1 ↔ core 3.3.11 pairing should be pinned exactly
   (`h2zero/NimBLE-Arduino@2.5.1`) when this env graduates from
   experimental.
5. pioarduino platform pin (`55.03.311`) tracks espressif's official core
   tarball — upgrading the pin re-verifies coex cheaply (10-min bench).

STATUS: DONE
