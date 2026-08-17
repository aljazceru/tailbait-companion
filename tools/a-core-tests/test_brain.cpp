/**
 * Host unit tests for the Track A detection-core fixes (A0/A1/A2).
 * Compiles src/brain.cpp unmodified against a tiny host shim (see run.sh)
 * — no Arduino, no hardware. Mirrors the plan's acceptance criteria:
 *
 *   A0  sim acceptance: 12 place creations + evictions; a 3-place device
 *                       still counts 3; stats never point at dead slots.
 *   A1  device-table eviction policy (protected rows survive, evictions
 *                       counted, insertion still works post-saturation).
 *   A2  runtime placeSim (NVS round-trip), two-scan confirmation, top-AP
 *                       merge guard, simInject one-shot bypass.
 *
 * A2.2 (fingerprint hysteresis) lives inside radio_wifi.cpp's esp_wifi
 * scan path and is verified on hardware — not host-testable here.
 */
#include "Arduino.h"     // shim (must come first: brain.h pulls <Arduino.h>)
#include "brain.h"
#include "util.h"
#include <Preferences.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

// brain.cpp references this (analyze() -> alerts); stub the radio out.
namespace clink {
void emitAlert(const char*, float, uint8_t, bool, bool) {}
}

static int fails = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

// ---- helpers ----
// unique, disjoint-by-tag fingerprint: makeFp(t1) vs makeFp(t2) => Jaccard 0
static void makeFp(uint8_t macs[][6], int8_t* rssi, uint8_t tag) {
  for (uint8_t i = 0; i < MAX_FP_APS; i++) {
    macs[i][0] = 0x02; macs[i][1] = 0x11; macs[i][2] = tag;
    macs[i][3] = 0x22; macs[i][4] = i;    macs[i][5] = 0x33;
    rssi[i] = (int8_t)(-40 - i);          // already sorted: [0] is the top AP
  }
}

// stage + confirm a brand-new place through the public API (2 scans)
static int8_t commitNewPlace(uint8_t tag) {
  uint8_t fm[MAX_FP_APS][6]; int8_t fr[MAX_FP_APS];
  makeFp(fm, fr, tag);
  CHECK(findOrCreatePlace(fm, fr, MAX_FP_APS) == PLACE_PENDING);  // scan 1
  g_hostMillis += 22000;                                          // ~1 cycle
  int8_t id = findOrCreatePlace(fm, fr, MAX_FP_APS);              // scan 2
  CHECK(id >= 0);
  g_hostMillis += 22000;
  return id;
}

static Device* mkDev(uint8_t n, uint32_t lastSeen) {
  uint8_t key[7] = { 2, 0, 0, 0, 0, n, K_WIFI_STA };
  Device* d = findDevice(key, true);
  CHECK(d != nullptr);
  strncpy(d->label, "t4dev", sizeof(d->label) - 1);
  d->lastSeenMs = lastSeen;
  return d;
}
static bool devAlive(uint8_t n) {
  uint8_t key[7] = { 2, 0, 0, 0, 0, n, K_WIFI_STA };
  return findDevice(key, false) != nullptr;
}

// ---- T1: A0 sim acceptance (mirrors workplan acceptance verbatim) ----
static void t1_simAcceptance() {
  printf("== T1: A0 sim acceptance (4x sim => 12 places, eviction, count=3)\n");
  dataWipe(); setPlaceSim(PLACE_SIM_NEW_DEFAULT);
  uint8_t mac[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x11 };
  for (int r = 0; r < 4; r++) {           // 4 x 3 unique places = 12 > 10
    g_hostMillis += 60000;
    CHECK(simInject(true, mac));
  }
  uint8_t key[7]; memcpy(key, mac, 6); key[6] = K_BLE;
  Device* d = findDevice(key, false);
  CHECK(d != nullptr);
  CHECK(countPlaces() == MAX_PLACES);     // table saturated, 2 slots recycled
  CHECK(devicePlaceCount(*d) == 3);       // <-- the acceptance: not inflated
  for (auto& s : d->stats)                // no stat may point at a dead slot
    if (s.live) CHECK(s.place < MAX_PLACES && places[s.place].used);
  analyze();
  CHECK(d->alerted);                      // ALERT fired (places=3)
  CHECK(d->lastScore >= MIN_THREAT_ALERT);
}

// ---- T2: A0 devicePlaceCount skips dead (unused) place slots ----
static void t2_deadSlotSkip() {
  printf("== T2: A0 dead place slots do not count\n");
  dataWipe(); setPlaceSim(PLACE_SIM_NEW_DEFAULT);
  int8_t p = commitNewPlace(0xA0);
  CHECK(p >= 0);
  uint8_t key[7] = { 9, 9, 9, 9, 9, 9, K_WIFI_STA };
  recordSighting(key, "t2dev", -55, p, false, false, false, K_WIFI_STA);
  Device* d = findDevice(key, false);
  CHECK(d != nullptr);
  CHECK(devicePlaceCount(*d) == 1);
  places[p].used = false;                 // slot died (e.g. wipe-without-sweep)
  CHECK(devicePlaceCount(*d) == 0);
  // recordSighting must also refuse the dead slot
  recordSighting(key, "t2dev", -55, p, false, false, false, K_WIFI_STA);
  CHECK(devicePlaceCount(*d) == 0);
}

// ---- T3: A0 recycling a place slot sweeps device stats + curPlace ----
static void t3_recycleSweep() {
  printf("== T3: A0 recycle sweep (oldest place evicted at 11th commit)\n");
  dataWipe(); setPlaceSim(PLACE_SIM_NEW_DEFAULT);
  int8_t pa = commitNewPlace(0xB1);
  CHECK(pa >= 0);
  uint8_t key[7] = { 1, 1, 1, 1, 1, 1, K_WIFI_STA };
  recordSighting(key, "t3dev", -50, pa, false, false, false, K_WIFI_STA);
  Device* d = findDevice(key, false);
  CHECK(d != nullptr);
  CHECK(devicePlaceCount(*d) == 1);
  curPlace = pa;                          // pretend the board is parked there
  for (uint8_t t = 0; t < MAX_PLACES; t++)
    CHECK(commitNewPlace(0xC0 + t) >= 0); // 10 more -> pa is oldest -> recycled
  CHECK(countPlaces() == MAX_PLACES);
  CHECK(devicePlaceCount(*d) == 0);       // stat row swept, not resurrected
  for (auto& s : d->stats) CHECK(!(s.live && s.place == (uint8_t)pa));
  CHECK(curPlace == -1);                  // dangling curPlace marker fixed
}

// ---- T4: A1 device-table eviction policy ----
static void t4_deviceEviction() {
  printf("== T4: A1 eviction policy (protected rows survive)\n");
  dataWipe(); setPlaceSim(PLACE_SIM_NEW_DEFAULT);
  uint32_t now = millis();
  Device* W = mkDev(1, 100);  W->whitelisted = true;   // ancient, whitelisted
  Device* A = mkDev(2, 101);  A->alerted = true;       // ancient, alerted
  int8_t p1 = commitNewPlace(0xD1);                    // M: ancient, 2 places
  int8_t p2 = commitNewPlace(0xD2);
  CHECK(p1 >= 0 && p2 >= 0);
  uint8_t mk[7] = { 3, 0, 0, 0, 0, 3, K_WIFI_STA };
  recordSighting(mk, "t4M", -50, p1, false, false, false, K_WIFI_STA);
  recordSighting(mk, "t4M", -52, p2, false, false, false, K_WIFI_STA);
  Device* M = findDevice(mk, false);
  CHECK(M != nullptr && devicePlaceCount(*M) == 2);
  M->lastSeenMs = 102;
  Device* X1 = mkDev(10, now - 12345);                 // oldest harmless row
  CHECK(X1 != nullptr);
  for (uint8_t i = 11; usedDeviceCount() < MAX_DEVICES; i++) mkDev(i, now);
  CHECK(usedDeviceCount() == MAX_DEVICES);

  uint8_t nk[7] = { 4, 0, 0, 0, 0, 4, K_WIFI_STA };
  Device* nd = findDevice(nk, true);                   // table full -> evict
  CHECK(nd != nullptr && memcmp(nd->key, nk, 7) == 0); // insertion worked
  nd->lastSeenMs = now + 1000;                         // recordSighting does this
  CHECK(nDevEvicted == 1);
  CHECK(usedDeviceCount() == MAX_DEVICES);
  CHECK(!devAlive(10));                                // X1 was the victim
  uint8_t kW[7] = { 2, 0, 0, 0, 0, 1, K_WIFI_STA };
  uint8_t kA[7] = { 2, 0, 0, 0, 0, 2, K_WIFI_STA };
  uint8_t kM[7] = { 3, 0, 0, 0, 0, 3, K_WIFI_STA };
  CHECK(findDevice(kW, false) != nullptr);             // whitelisted kept
  CHECK(findDevice(kA, false) != nullptr);             // alerted kept
  CHECK(findDevice(kM, false) != nullptr);             // 2-place kept

  uint8_t nk2[7] = { 5, 0, 0, 0, 0, 5, K_WIFI_STA };   // keeps working after
  Device* nd2 = findDevice(nk2, true);                 // saturation
  CHECK(nd2 != nullptr && nd2->lastSeenMs == 0);
  nd2->lastSeenMs = now + 2000;
  CHECK(nDevEvicted == 2);
  CHECK(!devAlive(11));                                // next-oldest X evicted

  dataWipe();                                          // everything whitelisted
  for (uint8_t i = 0; i < MAX_DEVICES; i++) mkDev(20 + i, 500)->whitelisted = true;
  uint8_t nk3[7] = { 6, 0, 0, 0, 0, 6, K_WIFI_STA };
  CHECK(findDevice(nk3, true) == nullptr);             // refuse, don't crash
  CHECK(nDevEvicted == 0);

  dataWipe();                                          // fallback: all alerted
  for (uint8_t i = 0; i < MAX_DEVICES; i++) mkDev(20 + i, 500 + i)->alerted = true;
  uint8_t nk4[7] = { 7, 0, 0, 0, 0, 7, K_WIFI_STA };
  CHECK(findDevice(nk4, true) != nullptr);             // oldest non-WL evicted
  CHECK(nDevEvicted == 1);
  CHECK(!devAlive(20));                                // the oldest alerted row
}

// ---- T5: A2.1 runtime placeSim threshold (NVS round-trip) ----
static void t5_placeSim() {
  printf("== T5: A2.1 placeSim runtime threshold + NVS\n");
  setPlaceSim(0.35f);
  CHECK(getPlaceSim() == 0.35f);
  setPlaceSim(0.90f);
  CHECK(getPlaceSim() == 0.90f);
  Preferences p;                                       // persisted value?
  p.begin("tailbait", true);
  CHECK(p.getFloat("placeSim", -1.0f) == 0.90f);
  p.end();
  setPlaceSim(0.0f); setPlaceSim(1.5f); setPlaceSim(NAN);
  CHECK(getPlaceSim() == 0.90f);                       // rejects nonsense/NaN
  setPlaceSim(PLACE_SIM_NEW_DEFAULT);                  // restore for T6/T7
}

// ---- T6: A2.3 two-scan confirmation ----
static void t6_twoScanConfirm() {
  printf("== T6: A2.3 two-scan confirmation\n");
  dataWipe(); setPlaceSim(PLACE_SIM_NEW_DEFAULT);
  uint8_t fa[MAX_FP_APS][6], fb[MAX_FP_APS][6], fc[MAX_FP_APS][6];
  int8_t ra[MAX_FP_APS], rb[MAX_FP_APS], rc[MAX_FP_APS];
  makeFp(fa, ra, 0xE1); makeFp(fb, rb, 0xE2); makeFp(fc, rc, 0xE3);
  CHECK(findOrCreatePlace(fa, ra, MAX_FP_APS) == PLACE_PENDING);
  CHECK(countPlaces() == 0);                           // staged, not committed
  int8_t id = findOrCreatePlace(fa, ra, MAX_FP_APS);
  CHECK(id >= 0);                                      // confirmed + committed
  CHECK(countPlaces() == 1);
  CHECK(findOrCreatePlace(fa, ra, MAX_FP_APS) == id);  // matches committed

  // alternating single glitches must never commit anything
  CHECK(findOrCreatePlace(fb, rb, MAX_FP_APS) == PLACE_PENDING);
  CHECK(findOrCreatePlace(fc, rc, MAX_FP_APS) == PLACE_PENDING); // replaces cand
  CHECK(findOrCreatePlace(fb, rb, MAX_FP_APS) == PLACE_PENDING);
  CHECK(countPlaces() == 1);

  // returning to a committed place drops the candidate
  CHECK(findOrCreatePlace(fa, ra, MAX_FP_APS) == id);
  CHECK(countPlaces() == 1);
}

// ---- T7: A2.4 top-AP merge guard ----
static void t7_mergeGuard() {
  printf("== T7: A2.4 top-AP merge guard (same top AP, J=0.6, sim=0.9)\n");
  dataWipe(); setPlaceSim(0.90f);
  uint8_t fa[MAX_FP_APS][6]; int8_t ra[MAX_FP_APS];
  makeFp(fa, ra, 0xF0);
  CHECK(findOrCreatePlace(fa, ra, MAX_FP_APS) == PLACE_PENDING);
  int8_t id = findOrCreatePlace(fa, ra, MAX_FP_APS);
  CHECK(id >= 0);
  uint32_t visits0 = places[id].visits;

  // candidate: same top AP, 6/8 members shared => Jaccard 6/10 = 0.6
  // (< 0.9 so it is NOT a match; >= 0.5 so it must merge, not create)
  uint8_t fc[MAX_FP_APS][6]; int8_t rc[MAX_FP_APS];
  memcpy(fc, fa, sizeof(fc)); memcpy(rc, ra, sizeof(rc));
  fc[6][2] = 0xF9; fc[7][2] = 0xF9;                    // two fresh members
  CHECK(findOrCreatePlace(fc, rc, MAX_FP_APS) == PLACE_PENDING);
  int8_t m = findOrCreatePlace(fc, rc, MAX_FP_APS);
  CHECK(m == id);                                      // folded into existing
  CHECK(countPlaces() == 1);
  CHECK(places[id].visits == visits0 + 1);             // visit folded
}

// ---- T8: simInject one-shot bypass (commits directly, drops pending) ----
static void t8_simBypass() {
  printf("== T8: A2.3 simInject commits directly + invalidates pending\n");
  dataWipe(); setPlaceSim(PLACE_SIM_NEW_DEFAULT);
  uint8_t fx[MAX_FP_APS][6]; int8_t rx[MAX_FP_APS];
  makeFp(fx, rx, 0xE5);
  CHECK(findOrCreatePlace(fx, rx, MAX_FP_APS) == PLACE_PENDING);  // staged
  uint8_t mac[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x99 };
  CHECK(simInject(true, mac));                         // 3 direct commits
  CHECK(countPlaces() == 3);
  // the staged candidate was dropped: same scan re-stages instead of
  // confirming against the pre-sim candidate (count stays 3, not 4)
  CHECK(findOrCreatePlace(fx, rx, MAX_FP_APS) == PLACE_PENDING);
  CHECK(countPlaces() == 3);
  uint8_t key[7]; memcpy(key, mac, 6); key[6] = K_BLE;
  Device* d = findDevice(key, false);
  CHECK(d != nullptr && devicePlaceCount(*d) == 3);
}

int main() {
  t1_simAcceptance();
  t2_deadSlotSkip();
  t3_recycleSweep();
  t4_deviceEviction();
  t5_placeSim();
  t6_twoScanConfirm();
  t7_mergeGuard();
  t8_simBypass();
  printf("== %d checks, %d failed ==\n", checks, fails);
  return fails ? 1 : 0;
}
