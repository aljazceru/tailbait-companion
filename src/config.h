/**
 * TailBait Companion — central configuration.
 *
 * Ported constants from the original tailbait-esp32.ino plus the new
 * companion-link (GATT) and sniffer tuning knobs.
 */
#pragma once
#include <Arduino.h>
#include <stdint.h>

// ================= firmware version =================
#define TB_FW_MAJOR 0
#define TB_FW_MINOR 2

// ================= hardware (TTGO T-Display v1.1) =================
#ifdef HAS_DISPLAY
#define TFT_MOSI 19
#define TFT_SCLK 18
#define TFT_CS    5
#define TFT_DC   16
#define TFT_RST  23
#define TFT_BL    4
#define BTN_L     0   // BOOT button (left)
#define BTN_R    35   // right button (input-only pin, external pullup)
#endif

// ================= device mode =================
// MODE_SENTINEL: standalone detector (original behavior). Streams only
//               alerts/summaries over the link when a phone connects.
// MODE_CARRY:   companion mode. Streams raw BLE + WiFi records live so the
//               phone app can geotag them with GPS and run full detection.
enum Mode : uint8_t { MODE_SENTINEL = 0, MODE_CARRY = 1 };

// ================= radio cycle (phase scheduler) =================
enum Phase : uint8_t { PH_BLE = 0, PH_SNIFF, PH_PLACE, PH_ANALYZE, PH_COUNT };
static const uint32_t PHASE_MS[PH_COUNT] = { 12000, 8000, 0 /*blocking*/, 0 };

// ================= data model sizes =================
static const size_t MAX_DEVICES   = 256;  // F15: 48 thrashed in FM-dense envs
                                           // (24k evictions/23h soak); ~130B/row
static const size_t MAX_PLACES    = 10;
static const size_t MAX_STATS     = 8;   // per-device place stats
static const size_t MAX_FP_APS    = 8;   // place fingerprint AP count
static const size_t MAX_WHITELIST = 16;

// ================= detection thresholds (mirror DetectionAlgorithm) ========
static const uint8_t  MIN_PLACES       = 3;     // alertThresholdCount
static const float    MIN_THREAT_ALERT = 0.5f;  // MIN_THREAT_SCORE_FOR_ALERT
// A2.1: new-place Jaccard threshold is RUNTIME (`placeSim` console cmd,
// NVS-persisted). Default 0.35 for mobile use; `placeSim 0.90` restores
// the strict place identity used for static bench testing.
static const float    PLACE_SIM_NEW_DEFAULT = 0.35f;
static const float    PLACE_MERGE_SIM  = 0.50f;  // A2.4: same top AP + J >= this -> merge
static const int8_t   PLACE_HYST_DB    = 10;     // A2.2: fingerprint membership hysteresis (dB)
static const int16_t  COMPANION_RSSI   = -50;   // isCompanionDevice()
static const float    COMPANION_COVER  = 0.8f;
static const uint8_t  COMPANION_MIN_PL = 5;

// threat weights — ThreatScoreCalculator.calculateEnhanced()
static const float W_MOVEMENT = 0.25f, W_LOCCOUNT = 0.18f, W_DEVTYPE = 0.15f,
                   W_SIGNAL = 0.12f, W_PLACEDIST = 0.12f, W_CONSIST = 0.10f,
                   W_TIMESPAN = 0.08f;

static const uint32_t HOUR_MS = 3600UL * 1000;
static const uint32_t DAY_MS  = 24 * HOUR_MS;

// ================= WiFi sniffer tuning =================
// Channels swept during the promiscuous phase (world 2.4 GHz).
static const uint8_t SNIFF_CHANNELS[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
static const size_t  SNIFF_CH_N = sizeof(SNIFF_CHANNELS);
static const uint16_t SNIFF_DWELL_MS_DEFAULT = 300;  // per-channel dwell
static const uint16_t SNIFF_DWELL_MIN = 50;
static const uint16_t SNIFF_DWELL_MAX = 2000;

// per-MAC rate gates for the companion record stream (avoid flooding GATT)
static const uint32_t GATE_BLE_MS    = 3000;  // BLE adv per MAC
static const uint32_t GATE_STA_MS    = 5000;  // WiFi station data per MAC
static const uint32_t GATE_PROBE_MS  = 5000;  // WiFi probe per MAC
static const uint32_t GATE_BEACON_MS = 20000; // AP beacon per BSSID
static const uint32_t GATE_ASSOC_MS  = 5000;  // assoc/reassoc-req per MAC

// ================= companion link (GATT) =================
// Persistent link: NimBLE stays up across WiFi phases (controller coex).
// Possible on ESP32-S3/C3; NOT possible on classic ESP32 (prebuilt libs
// assert in coex_core_enable both init orders — windowed link there).
#ifndef TB_PERSISTENT_LINK
#define TB_PERSISTENT_LINK 0
#endif
// Custom 128-bit UUIDs (mnemonic tail: 0x7461696c6261 == "tailba")
#define TB_LINK_SVC_UUID   "a7f00001-e8a4-4b0e-a1c3-7461696c6261"
#define TB_LINK_DATA_UUID  "a7f00002-e8a4-4b0e-a1c3-7461696c6261" // notify: records
#define TB_LINK_CTRL_UUID  "a7f00003-e8a4-4b0e-a1c3-7461696c6261" // write: commands
#define TB_LINK_STAT_UUID  "a7f00004-e8a4-4b0e-a1c3-7461696c6261" // read/notify

// record ring buffer for the link (drop-oldest)
static const size_t LINK_RING_SIZE = 8192;
// max notifications per clink::pump() call (GATT backpressure)
static const uint8_t LINK_MAX_NOTIF_PER_PUMP = 8;  // batches per pump; records
// are packed several per notification up to MTU space (N2/F13 drop fix)
