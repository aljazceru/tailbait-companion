/**
 * TailBait Companion — detection core (brain).
 *
 * Port of the standalone detection model from tailbait-esp32.ino:
 *   - Device/Place tables (RAM working set)
 *   - place = fingerprint of top-N AP BSSIDs, Jaccard similarity
 *   - recordSighting() device/place correlation
 *   - 7-factor threat score (ThreatScoreCalculator.calculateEnhanced port)
 *   - analyze() -> top alerts + clink::emitAlert()
 *   - whitelist (NVS) + simulation injection
 */
#pragma once
#include <Arduino.h>
#include <stdint.h>
#include "config.h"

// device kinds (key[6] discriminator for plain-MAC rows)
enum DevKind : uint8_t { K_BLE = 0, K_WIFI_STA, K_WIFI_SHADOW };

struct PlaceStat {
  bool     live;
  uint8_t  place;
  uint32_t firstMs, lastMs;
  int8_t   bestRssi;
};

struct Device {
  bool     used;
  uint8_t  key[7];             // MAC(6)+kind, or 'F','M'+pubkey fingerprint
  char     label[17];
  uint8_t  kind;
  bool     isTracker;
  bool     findMySeparated;
  bool     randomizedMac;
  int8_t   highestRssi;
  uint32_t firstSeenMs, lastSeenMs;
  uint16_t hits;
  float    lastScore;
  bool     alerted;
  bool     whitelisted;
  PlaceStat stats[MAX_STATS];
};

struct Place {
  bool     used;
  uint32_t firstMs, lastMs;
  uint8_t  macs[MAX_FP_APS][6];
  int8_t   rssi[MAX_FP_APS];
  uint8_t  nAps;
  uint32_t visits;
};

struct AlertRow { Device* dev; float score; };

// ---- state (defined in brain.cpp) ----
extern Device devices[MAX_DEVICES];
extern Place  places[MAX_PLACES];
extern uint8_t whitelist[MAX_WHITELIST][6];
extern size_t  wlCount;
extern int8_t  curPlace;              // most recent place id
extern uint32_t nBleSeen, nWifiSeen, cycleCount;
extern AlertRow alertRows[6];
extern uint8_t  alertCount;
extern uint32_t nDevEvicted;       // A1: policy evictions since wipe

// ---- places ----
// findOrCreatePlace() result when a new-place candidate is awaiting its
// confirming second scan (A2.3). Callers keep the previous curPlace.
static const int8_t PLACE_PENDING = -2;
float placeSimilarity(const Place& a, const Place& b);
int8_t findOrCreatePlace(const uint8_t macs[][6], const int8_t* rssi, uint8_t n);
uint8_t countPlaces();

// ---- A2.1: runtime new-place threshold (NVS-persisted, default 0.35) ----
float getPlaceSim();
void setPlaceSim(float v);          // clamps to (0,1]; persists + emits place_sim

// ---- devices ----
Device* findDevice(const uint8_t* key7, bool create);
void recordSighting(const uint8_t* key7, const char* label, int8_t rssi,
                    int8_t placeIdx, bool isTracker, bool separated,
                    bool randMac, uint8_t kind);
uint8_t devicePlaceCount(const Device& d);

// ---- detection ----
void analyze();                      // rescore + rebuild alert rows

// ---- whitelist (NVS-backed) ----
bool wlAdd(const uint8_t* mac);
void wlClear();
void wlLoad();   // call once at boot (main)

// ---- housekeeping ----
void dataWipe();                     // wipe device/place tables (not whitelist)
bool simInject(bool tracker, const uint8_t mac[6]);
uint8_t usedDeviceCount();
