# ESP32-S3 coexistence spike

Answers one question with hardware evidence: **can WiFi promiscuous
sniffing and a NimBLE GATT server run simultaneously on the S3FN8?**

## Result: YES — with ESP-IDF. NO — with Arduino.

| Build | Result |
|---|---|
| Arduino core (2.0.x prebuilt libs), WiFi-first | abort in `coex_core_enable` at `esp_bt_controller_enable` |
| Arduino core, BT-first | abort in `coex_core_enable` at `esp_wifi_start` |
| **ESP-IDF 5.5.3 + `CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`** | **both stacks up simultaneously, 170+ s stable, heap flat** |

Live proof (2025-08-17 session):
- `coexist: coex firmware version: 093e3d2` loaded,
  `wifi:Coexist!!! Wi-Fi station would only keep waked when available`
- WiFi sniffer: ~7 mgmt frames/s while channel-hopping 1-13
- BLE: advertising as the real tailbait link service; phone harness
  (com.tailbait.e2e) scan-hit → CONNECTED → service discovered → MTU 247
  **while the sniffer kept capturing** (`conn=1`, counters climbing)

So the blocker is purely the Arduino core's prebuilt libraries (no
coexistence sdkconfig on ANY target — classic ESP32 behaves identically).
The silicon is fine.

## Build & run

    pio run -e s3-coex -t upload --upload-port /dev/ttyUSB0
    pio device monitor   # heartbeats every 5 s: frames/ch/conn/heap

The spike advertises the tailbait companion service UUID, so the phone
harness can connect to it directly for cross-verification.

## Migration implication

Porting `tailbait-companion` to `framework = espidf` (IDF 5.x) unlocks the
persistent-link design (TB_PERSISTENT_LINK=1): continuous GATT streaming,
no windowed reconnection dance, BLE_ADV forwarding at all times. Most
modules are plain C++ already; the port swaps Arduino APIs (Serial,
millis, Preferences) for IDF equivalents and NimBLE-Arduino for the IDF
NimBLE host (or the esp-nimble-cpp wrapper, which keeps the C++ API).
