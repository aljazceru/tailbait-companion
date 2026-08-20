# TailBait-Companion

ESP32 companion firmware for [TailBait](https://github.com/aljazceru/tailbait) — the anti-stalking
detector for Android. Evolved from the standalone
[tailbait-esp32](https://github.com/aljazceru/tailbait-esp32) port into a **dual-mode** device.

Built and verified with PlatformIO for four boards (TTGO T-Display v1.1,
generic ESP32, ESP32-S3, ESP32-C3).

## Two modes

**SENTINEL (default)** — the original standalone behavior, unchanged:
continuously watches BLE + WiFi around it, computes "places" from
surrounding-AP fingerprints (Jaccard similarity, no GPS needed), scores
devices with the same 7-factor threat model as the Android app, alerts on
the display/serial. Leave it wall-powered at home/office/hotel.

**CARRY** — in addition, streams raw radio records over a BLE GATT link to
the TailBait app, which geotags them with phone GPS and runs the full
detection pipeline (fingerprints, MAC-rotation linking, maps). The phone
gets data from a radio spectrum it is deliberately blinded to, and from an
unthrottled scanner that Android background limits can't touch.

Switch at runtime: serial `mode carry|sentinel`, GATT control write, or via
the app. Persisted in NVS. The GATT server always runs; in sentinel mode
it carries alerts/status only (raw backlog would overflow any link after
hours — backlog sync is future work).

## What it sees

- **WiFi (promiscuous, channel-hopping)**: probe requests (client MAC,
  randomized-MAC flag, directed-probe SSIDs -> shadow identity), station
  data frames, AP beacons (hotspot-follow detection on the phone), and
  association requests (client MAC + SSID of the network being joined).

  Note for app-side hotspot-follow: modern Android sends probes with an
  EMPTY SSID for visible networks (wildcard probes; directed SSID probes
  only target hidden networks). Correlate probe-MAC co-occurrence with
  beacon BSSIDs instead of relying on probe SSIDs; the assoc-req record
  (type 06) is the deterministic "joined network X" event.

- **BLE** advertisements: tracker service UUIDs (SmartTag, Find My, Tile,
  Chipolo, Pebblebee, Cube, eufy, JioTag, Google FMDN), Apple Find My
  offline-finding frames with separated-from-owner bit and pubkey
  fingerprint key (survives AirTag MAC rotation).
- **WiFi** (promiscuous, channel-hopping): probe requests (client MAC,
  randomized-MAC flag, directed-probe SSIDs -> shadow identity), station
  data frames, and AP beacons (hotspot-follow detection on the phone).

## Radio scheduling

Single radio, time-sliced: BLE scan (12 s) → promiscuous WiFi sniff
(8 s, hops channels 1–13, dwell configurable 50–2000 ms, default 300 ms)
→ AP scan for place fingerprint (~2 s) → analyze → repeat.

The NimBLE stack stays initialized for the whole firmware lifetime
(GATT server for the phone link); the scheduler stops only the client
*scan* during WiFi phases. Controller software coexistence keeps a live
link breathing through WiFi phases at reduced throughput.

## Link protocol (GATT)

Service `a7f00001-e8a4-4b0e-a1c3-7461696c6261` (tail bytes spell
"tailba"). Just Works LE-secure-connections bonding is requested on
connect; the bond persists. MTU ≥ 83 recommended (Android clients
default to 247).

- **DATA** `...0002` (notify) — TLV record stream, little-endian:
  - `01 BLE_ADV`   mac[6] rssi(i8) t(u32) advLen(u8) adv[]
  - `02 WIFI_PROBE` mac[6] rssi(i8) ch(u8) t(u32) ssidLen(u8) ssid[]
  - `03 WIFI_STA`  mac[6] rssi(i8) ch(u8) t(u32)
  - `06 WIFI_ASSOC` mac[6] rssi(i8) ch(u8) t(u32) ssidLen(u8) ssid[]  (assoc/reassoc request)
  - `04 WIFI_BEACON` mac[6] rssi(i8) ch(u8) t(u32) ssidLen(u8) ssid[] flags(u8)
    (flags b0 = privacy/encrypted — wardriving metadata)
  - `05 ALERT`     score255(u8) places(u8) flags(u8) labelLen(u8) label[]
  - `10 STATUS`    fwMaj fwMin mode subscribed tsync phase placeCnt devCnt
    (u8×8) heap(u32) drops(u32) ble(u32) wifi(u32) cycle(u32) dwell(u16) rsv(u16)
  - `t` is epoch-ms once time-synced, otherwise device millis (since boot).
    Phone should SET_TIME immediately after subscribing.
- **CTRL** `...0003` (write):
  - `01 SET_TIME epochMs(u64)` · `02 SET_MODE u8` · `03 FLUSH` (no-op v1)
  - `04 SET_CFG dwellMs(u16)` · `05 REQ_STATUS`
- **STAT** `...0004` (read/notify) — STATUS record.

Records are rate-gated per MAC (BLE 3 s, probe/sta 5 s, beacon 20 s) and
buffered in a 8 KB drop-oldest ring; drops are counted in STATUS.

## Serial console (115200)

    help | devices | places | alerts
    sim tracker AA:BB:CC:DD:EE:01   # inject synthetic stalker (demo/test)
    sim phone  AA:BB:CC:DD:EE:02
    wl | wl add AA:BB:CC:DD:EE:FF | wl clear
    wipe
    mode [carry|sentinel]            # companion link mode
    dwell [ms]                       # sniffer channel dwell
    placeSim [0..1]                  # new-place Jaccard threshold (NVS)
    link                             # link status
    tsync <epochSeconds>             # manual time sync

Buttons (TTGO): **LEFT** cycles pages, **RIGHT** on alerts whitelists the
top device, **hold both** clears the whitelist.

## Building

    pip install platformio
    pio run -e ttgo-t-display   # or esp32dev / esp32-s3 / esp32-c3
    pio run -e ttgo-t-display -t upload
    pio device monitor

Plain boards (esp32dev/S3/C3) build without the display module
(`HAS_DISPLAY` compile guard); serial console is the interface.

## Divergence from the Android app

- No GPS: "place" = AP-fingerprint dissimilarity, not meters (carry mode
  fixes this on the phone side — the device itself stays GPS-less).
- 48-device / 10-place working set in RAM.
- Find My parsing matches `ManufacturerDataParser.kt` byte-for-byte
  (status byte at md[4], pubkey fingerprint from md[5..]; the v0 standalone
  sketch read these off-by-one — fixed here).
- Known v1 gaps: link characteristics are not access-controlled at the
  GATT layer (bonding is requested but not enforced; phone-side gating +
  encrypted attrs are next), beacon/probe capture is not part of local
  sentinel detection yet (streamed to phone only), no LittleFS backlog
  sync for sentinel mode.

## Tuning

- `placeSim <0..1>` — Jaccard threshold for "new place". Runtime +
  NVS-persisted (default `0.35`); `placeSim 0.90` restores the strict
  place identity used for static bench testing.
- Place churn guards (A2): fingerprints keep the current place's APs
  until they drop ≥ `PLACE_HYST_DB` (10 dB) below the weakest member;
  a new place commits only after a second consecutive agreeing scan
  (`place_pending` meanwhile); same top AP + Jaccard ≥ `PLACE_MERGE_SIM`
  (0.5) merges into the existing place instead of creating one.
- `MIN_PLACES`, `MIN_THREAT_ALERT` — as in the app (3, 0.5).
- `SNIFF_DWELL_MS_DEFAULT`, `PHASE_MS` — sniffer cadence.
- `MAX_*` — memory budget for the device/place tables.

See [the deep-dive doc](https://github.com/aljazceru/tailbait/blob/main/docs/esp32-companion-deep-dive.md)
for the full design rationale (why GATT backhaul, randomization reality, roadmap).
