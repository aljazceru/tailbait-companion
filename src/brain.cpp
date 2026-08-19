#include "brain.h"
#include "util.h"
#include "link.h"
#include <Preferences.h>

Device devices[MAX_DEVICES];
Place  places[MAX_PLACES];
uint8_t whitelist[MAX_WHITELIST][6];
size_t  wlCount = 0;
int8_t  curPlace = -1;
uint32_t nBleSeen = 0, nWifiSeen = 0, cycleCount = 0;
AlertRow alertRows[6];
uint8_t  alertCount = 0;
uint32_t nDevEvicted = 0;   // A1: devices dropped to make room (policy, not silent)

static Preferences prefs;

// A2.3: new-place candidate awaiting a confirming second scan. Place-shaped
// so placeSimilarity() can score it; `used` doubles as the live flag.
static Place pendingCand = {};

// ---- A2.1: runtime new-place threshold (NVS-persisted) ----
static bool  simLoaded = false;
static float placeSimNew = PLACE_SIM_NEW_DEFAULT;

static void placeSimLoad() {   // lazy: NVS is up once the Arduino core is
  if (simLoaded) return;       // initialized; first caller happens well after
  simLoaded = true;
  prefs.begin("tailbait", true);
  placeSimNew = prefs.getFloat("placeSim", PLACE_SIM_NEW_DEFAULT);
  prefs.end();
}

float getPlaceSim() {
  placeSimLoad();
  return placeSimNew;
}

void setPlaceSim(float v) {
  if (!(v > 0.0f && v <= 1.0f)) return;      // reject nonsense + NaN
  placeSimNew = v;
  simLoaded = true;
  prefs.begin("tailbait", false);
  prefs.putFloat("placeSim", v);
  prefs.end();
  pendingCand = {};                          // threshold change invalidates it
  jout("{\"ev\":\"place_sim\",\"v\":" + String(v, 2) + "}");
}

// ============================ places ============================
float placeSimilarity(const Place& a, const Place& b) {
  if (!a.nAps || !b.nAps) return 0;
  uint8_t inter = 0;
  for (uint8_t i = 0; i < a.nAps; i++)
    for (uint8_t j = 0; j < b.nAps; j++)
      if (macEq(a.macs[i], b.macs[j])) { inter++; break; }
  return (float)inter / (uint8_t)(a.nAps + b.nAps - inter);  // Jaccard
}

// A0: kill device stats pointing at a place slot that is being recycled /
// dropped, so stale rows cannot corrupt counts against the new occupant.
static void sweepPlaceStats(uint8_t slot) {
  for (auto& d : devices)
    if (d.used)
      for (auto& s : d.stats)
        if (s.live && s.place == slot) s.live = false;
  if (curPlace == (int8_t)slot) curPlace = -1;   // no dangling current place
}

// Commit a fingerprint as a place, NOW: A2.4 merge guard, slot allocation
// (with the A0 recycle sweep) and the place_new event. Used by the confirmed
// two-scan path and by simInject() (one-shot sim bypasses confirmation).
static int8_t commitPlace(const uint8_t macs[][6], const int8_t* rssi, uint8_t n) {
  if (n > MAX_FP_APS) n = MAX_FP_APS;         // fingerprint arrays are MAX_FP_APS
  Place tmp = {};
  tmp.nAps = n;
  memcpy(tmp.macs, macs, n * 6);
  memcpy(tmp.rssi, rssi, n);
  char top1[18]; hexMac(macs[0], top1, sizeof(top1));
  // A2.4 top-AP merge guard: same strongest AP + Jaccard >= PLACE_MERGE_SIM
  // => fold into the existing place instead of creating a near-duplicate.
  // (The candidate never held device stats, so nothing needs redirecting.)
  for (uint8_t i = 0; i < MAX_PLACES; i++) {
    if (!places[i].used || !places[i].nAps || !n) continue;
    if (!macEq(places[i].macs[0], macs[0])) continue;
    if (placeSimilarity(places[i], tmp) < PLACE_MERGE_SIM) continue;
    places[i].lastMs = millis();
    places[i].visits++;
    jout("{\"ev\":\"place_merge\",\"id\":" + String(i) +
         ",\"top\":\"" + top1 + "\"}");
    return (int8_t)i;
  }
  int8_t slot = -1;
  for (uint8_t i = 0; i < MAX_PLACES; i++)
    if (!places[i].used) { slot = i; break; }
  if (slot < 0) {
    uint32_t oldest = UINT32_MAX;
    for (uint8_t i = 0; i < MAX_PLACES; i++)
      if (places[i].lastMs < oldest) { oldest = places[i].lastMs; slot = i; }
  }
  sweepPlaceStats((uint8_t)slot);   // A0: recycle must not orphan stats
  Place& p = places[slot];
  p.used = true;
  p.nAps = n;
  memcpy(p.macs, macs, n * 6);
  memcpy(p.rssi, rssi, n);
  p.visits = 1;
  p.firstMs = p.lastMs = millis();
  jout("{\"ev\":\"place_new\",\"id\":" + String(slot) + ",\"aps\":" + String(n) +
       ",\"top\":\"" + top1 + "\"}");
  return slot;
}

// A2.3: two-scan confirmation. A scan dissimilar (< threshold) from ALL
// committed places only STAGES a candidate; the place is committed when the
// next scan is also dissimilar from all committed places AND similar to the
// candidate. Any match against a committed place drops the candidate.
int8_t findOrCreatePlace(const uint8_t macs[][6], const int8_t* rssi, uint8_t n) {
  if (!n) return -1;
  if (n > MAX_FP_APS) n = MAX_FP_APS;         // fingerprint arrays are MAX_FP_APS
  Place tmp = {};
  tmp.nAps = n;
  memcpy(tmp.macs, macs, n * 6);
  memcpy(tmp.rssi, rssi, n);
  float sim = getPlaceSim();
  float bestSim = 0; int8_t bestIdx = -1;
  for (uint8_t i = 0; i < MAX_PLACES; i++) {
    if (!places[i].used) continue;
    float s = placeSimilarity(places[i], tmp);
    if (s > bestSim) { bestSim = s; bestIdx = i; }
  }
  if (bestSim >= sim) {                       // still at a known place
    pendingCand = {};
    return bestIdx;
  }
  if (pendingCand.used) {                     // second scan decides candidate
    bool confirmed = placeSimilarity(pendingCand, tmp) >= sim;
    pendingCand = {};
    if (confirmed)
      return commitPlace(macs, rssi, n);      // confirmed -> commit (A2.4 guard inside)
    // else: fall through, stage this scan as the new candidate
  }
  pendingCand.used = true;
  pendingCand.nAps = n;
  memcpy(pendingCand.macs, macs, n * 6);
  memcpy(pendingCand.rssi, rssi, n);
  return PLACE_PENDING;
}

uint8_t countPlaces() {
  uint8_t n = 0;
  for (auto& p : places) n += p.used;
  return n;
}

uint8_t usedDeviceCount() {
  uint8_t n = 0;
  for (auto& d : devices) n += d.used;
  return n;
}

// ============================ devices ============================
// A1: eviction candidate = oldest lastSeenMs among devices that are NOT
// whitelisted, NOT alerted, and seen at <= 1 place (harmless one-placers).
// Fallback: oldest lastSeenMs overall except whitelisted.
// F15: Find My fingerprint rows (key starts 'F','M') are exactly the class
// the detector exists to track across MAC rotation — protect them from the
// strict eviction pass; the fallback pass may still take them if the table
// contains nothing else evictable.
static bool isFmRow(const Device& d) { return d.key[0] == 'F' && d.key[1] == 'M'; }

static Device* pickEvictee(bool strict) {
  Device* best = nullptr;
  for (auto& d : devices) {
    if (!d.used || d.whitelisted) continue;
    if (strict && (d.alerted || isFmRow(d) || devicePlaceCount(d) > 1)) continue;
    if (!best || d.lastSeenMs < best->lastSeenMs) best = &d;
  }
  return best;
}

static Device* evictDevice() {
  Device* v = pickEvictee(true);
  if (!v) v = pickEvictee(false);
  if (!v) return nullptr;             // everything pinned — give up
  nDevEvicted++;
  char macS[18]; hexMac(v->key, macS, sizeof(macS));
  jout("{\"ev\":\"dev_evict\",\"mac\":\"" + String(macS) +
       "\",\"id\":\"" + String(v->label) +
       "\",\"ageMs\":" + String(millis() - v->lastSeenMs) +
       ",\"places\":" + String(devicePlaceCount(*v)) +
       ",\"hits\":" + String(v->hits) +
       ",\"total\":" + String(nDevEvicted) + "}");
  memset(v, 0, sizeof(Device));
  return v;
}

Device* findDevice(const uint8_t* key7, bool create) {
  for (auto& d : devices)
    if (d.used && memcmp(d.key, key7, 7) == 0) return &d;
  if (!create) return nullptr;
  Device* slot = nullptr;
  for (auto& d : devices)
    if (!d.used) { slot = &d; break; }
  if (!slot) slot = evictDevice();   // A1: evict-then-insert, never drop
  if (!slot) return nullptr;
  memset(slot, 0, sizeof(Device));
  memcpy(slot->key, key7, 7);
  slot->used = true;
  slot->highestRssi = -128;
  slot->kind = key7[6];
  return slot;
}

void recordSighting(const uint8_t* key7, const char* label, int8_t rssi,
                    int8_t placeIdx, bool isTracker, bool separated,
                    bool randMac, uint8_t kind) {
  Device* d = findDevice(key7, true);
  if (!d) return;
  strncpy(d->label, label, sizeof(d->label) - 1);
  d->isTracker |= isTracker;
  d->findMySeparated |= separated;
  d->randomizedMac |= randMac;
  d->kind = kind;
  uint32_t t = millis();
  if (!d->firstSeenMs) d->firstSeenMs = t;
  d->lastSeenMs = t;
  d->hits++;
  if (rssi > d->highestRssi) d->highestRssi = rssi;
  if (!d->whitelisted) {
    for (size_t i = 0; i < wlCount; i++)
      if (macEq(whitelist[i], key7)) { d->whitelisted = true; break; }
  }
  if (d->whitelisted || placeIdx < 0 || placeIdx >= (int8_t)MAX_PLACES ||
      !places[placeIdx].used)
    return;   // A0: never record against a dead/recycled place slot
  PlaceStat* ps = nullptr;
  for (auto& s : d->stats)
    if (s.live && s.place == placeIdx) { ps = &s; break; }
  if (!ps)
    for (auto& s : d->stats)
      if (!s.live) { ps = &s; memset(ps, 0, sizeof(*ps)); ps->live = true;
                     ps->place = placeIdx; ps->bestRssi = -128; break; }
  if (!ps) {  // evict least-recently-seen stat slot
    ps = &d->stats[0];
    for (auto& s : d->stats) if (s.lastMs < ps->lastMs) ps = &s;
    memset(ps, 0, sizeof(*ps));
    ps->live = true; ps->place = placeIdx; ps->bestRssi = -128;
  }
  ps->lastMs = t;
  if (rssi > ps->bestRssi) ps->bestRssi = rssi;
}

uint8_t devicePlaceCount(const Device& d) {
  bool seen[MAX_PLACES] = {};
  for (auto& s : d.stats)
    if (s.live && s.place < MAX_PLACES && places[s.place].used)  // A0: skip dead/recycled slots
      seen[s.place] = true;
  uint8_t n = 0;
  for (uint8_t i = 0; i < MAX_PLACES; i++) n += seen[i];
  return n;
}

// companion filter — DetectionAlgorithm.isCompanionDevice()
static bool isCompanion(const Device& d) {
  uint8_t userPlaces = countPlaces();
  if (userPlaces < COMPANION_MIN_PL) return false;
  if (d.highestRssi < COMPANION_RSSI) return false;
  return (float)devicePlaceCount(d) / userPlaces >= COMPANION_COVER;
}

// signal strength factor — SignalStrength.fromRssi().threatWeight
static float signalScore(int8_t rssi) {
  if (rssi >= -35) return 1.0f;    // VERY_STRONG
  if (rssi >= -50) return 0.75f;   // STRONG
  if (rssi >= -65) return 0.5f;    // MEDIUM
  if (rssi >= -80) return 0.25f;   // WEAK
  return 0.1f;                     // VERY_WEAK
}

// device type factor — calculateEnhancedDeviceTypeScore()
static float deviceTypeScore(const Device& d) {
  float base;
  if (d.isTracker) base = 1.0f;
  else if (d.kind == K_WIFI_STA || d.kind == K_WIFI_SHADOW) base = 0.8f;  // phones
  else base = 0.3f;
  float score = base * 0.7f;
  if (d.findMySeparated) score += d.isTracker ? 0.3f : 0.15f;
  else if (d.randomizedMac) score += 0.1f;
  return clamp01(score);
}

static void recordTimes(const Device& d, uint32_t& spanMs, uint32_t& avgGapMs) {
  uint32_t ts[MAX_STATS]; uint8_t n = 0;
  for (auto& s : d.stats)
    if (s.live) ts[n++] = s.lastMs;
  if (n < 2) { spanMs = 0; avgGapMs = UINT32_MAX; return; }
  for (uint8_t i = 0; i < n; i++)
    for (uint8_t j = i + 1; j < n; j++)
      if (ts[j] < ts[i]) { uint32_t t = ts[i]; ts[i] = ts[j]; ts[j] = t; }
  spanMs = ts[n - 1] - ts[0];
  uint32_t sum = 0;
  for (uint8_t i = 0; i + 1 < n; i++) sum += ts[i + 1] - ts[i];
  avgGapMs = sum / (n - 1);
}

// avg pairwise fingerprint dissimilarity — the "distance" analog
static float placeDistanceScore(const Device& d) {
  float sum = 0; uint8_t pairs = 0;
  for (uint8_t i = 0; i < MAX_STATS; i++) {
    if (!d.stats[i].live) continue;
    for (uint8_t j = i + 1; j < MAX_STATS; j++) {
      if (!d.stats[j].live) continue;
      if (!places[d.stats[i].place].used || !places[d.stats[j].place].used) continue;
      sum += 1.0f - placeSimilarity(places[d.stats[i].place], places[d.stats[j].place]);
      pairs++;
    }
  }
  return pairs ? sum / pairs : 0;
}

// main score — port of ThreatScoreCalculator.calculateEnhanced()
static float threatScore(const Device& d, float& movementOut) {
  uint8_t pl = devicePlaceCount(d);
  uint8_t userPlaces = countPlaces();
  movementOut = userPlaces ? clamp01((float)pl / userPlaces) : 0;

  uint32_t spanMs, avgGapMs;
  recordTimes(d, spanMs, avgGapMs);

  float s = 0;
  s += movementOut * W_MOVEMENT;
  s += clamp01(pl / 6.0f) * W_LOCCOUNT;
  s += deviceTypeScore(d) * W_DEVTYPE;
  s += signalScore(d.highestRssi) * W_SIGNAL;
  s += placeDistanceScore(d) * W_PLACEDIST;
  float consist = avgGapMs == UINT32_MAX ? 0.13f
                  : avgGapMs < HOUR_MS ? 1.0f
                  : avgGapMs < 6 * HOUR_MS ? 0.67f
                  : avgGapMs < DAY_MS ? 0.33f : 0.13f;
  s += consist * W_CONSIST;
  float timeS = spanMs < HOUR_MS ? 0.25f : spanMs < DAY_MS ? 0.75f : 1.0f;
  s += timeS * W_TIMESPAN;
  return clamp01(s);
}

// ============================ analysis / alerts ============================
void analyze() {
  alertCount = 0;
  for (auto& d : devices) {
    if (!d.used || d.whitelisted) continue;
    uint8_t pl = devicePlaceCount(d);
    if (pl < MIN_PLACES) { d.lastScore = 0; continue; }
    if (isCompanion(d)) continue;
    float mv;
    float score = threatScore(d, mv);
    bool reAlert = d.alerted && score > d.lastScore + 0.1f;
    d.lastScore = score;
    if (score < MIN_THREAT_ALERT) continue;

    // insertion into top-6 (highest first)
    uint8_t idx = alertCount < 6 ? alertCount++ : 5;
    while (idx > 0 && alertRows[idx - 1].score < score) {
      if (idx < 5) alertRows[idx] = alertRows[idx - 1];
      idx--;
    }
    alertRows[idx].dev = &d;
    alertRows[idx].score = score;
    if (alertCount > 6) alertCount = 6;

    if (!d.alerted || reAlert) {
      d.alerted = true;
      jout("{\"ev\":\"ALERT\",\"id\":\"" + String(d.label) +
           "\",\"score\":" + String(score, 2) +
           ",\"places\":" + String(pl) +
           (d.isTracker ? ",\"tracker\":true" : "") +
           (d.findMySeparated ? ",\"separated\":true" : "") + "}");
      clink::emitAlert(d.label, score, pl, d.isTracker, d.findMySeparated);
    }
  }
}

// ============================ whitelist (NVS) ============================
static void wlSave() {
  prefs.begin("tailbait", false);
  prefs.putBytes("wl", whitelist, wlCount * 6);
  prefs.end();
}

bool wlAdd(const uint8_t* mac) {
  if (wlCount >= MAX_WHITELIST) return false;
  for (size_t i = 0; i < wlCount; i++)
    if (macEq(whitelist[i], mac)) return true;  // already there
  memcpy(whitelist[wlCount++], mac, 6);
  wlSave();
  for (auto& d : devices)
    if (d.used && macEq(d.key, mac)) d.whitelisted = true;
  return true;
}

void wlClear() {
  wlCount = 0;
  wlSave();
  for (auto& d : devices) d.whitelisted = false;
}

void wlLoad() {
  prefs.begin("tailbait", true);
  wlCount = prefs.getBytesLength("wl") / 6;
  if (wlCount > MAX_WHITELIST) wlCount = MAX_WHITELIST;
  if (wlCount) prefs.getBytes("wl", whitelist, wlCount * 6);
  prefs.end();
}

// ============================ housekeeping ============================
void dataWipe() {
  memset(devices, 0, sizeof(devices));
  memset(places, 0, sizeof(places));
  pendingCand = {};                 // drop any unconfirmed candidate
  curPlace = -1; nBleSeen = nWifiSeen = 0; alertCount = 0; nDevEvicted = 0;
}

// ---- simulation: inject a synthetic stalker seen at 3 synthetic places ----
// One-shot by design (A2): commits places directly, bypassing the two-scan
// confirmation. Each call uses a fresh AP nonce so repeated injections
// also exercise place-table eviction (A0 recycle sweep), and resets the
// target device's place stats — every shot is a fresh scenario.
bool simInject(bool tracker, const uint8_t mac[6]) {
  static uint8_t nonce = 0;
  nonce++;                                     // unique APs per call
  pendingCand = {};                  // sim commits invalidate any staged candidate
  const uint8_t NPL = 3;                        // 3 distinct places
  int8_t made[NPL];
  for (uint8_t p = 0; p < NPL; p++) {
    uint8_t fm[MAX_FP_APS][6]; int8_t fr[MAX_FP_APS];
    for (uint8_t i = 0; i < MAX_FP_APS; i++) {  // unique fake APs per place
      fm[i][0] = 0x02; fm[i][1] = 0xDE; fm[i][2] = (uint8_t)(0xAD ^ nonce);
      fm[i][3] = (uint8_t)(0xB0 | p); fm[i][4] = i; fm[i][5] = (uint8_t)(0x50 + p * 0x11 + i);
      fr[i] = (int8_t)(-40 - i * 3);
    }
    made[p] = commitPlace(fm, fr, MAX_FP_APS);   // direct commit — one-shot sim
  }
  uint8_t key[7]; memcpy(key, mac, 6); key[6] = K_BLE;
  uint32_t t = millis();
  Device* d = findDevice(key, true);
  if (!d) return false;
  for (auto& s : d->stats) s.live = false;     // fresh scenario per shot
  d->alerted = false; d->lastScore = 0;
  strncpy(d->label, tracker ? "SimAirTag" : "SimPhone", 16);
  d->kind = K_BLE; d->isTracker = tracker; d->findMySeparated = tracker;
  d->randomizedMac = !tracker;
  d->highestRssi = -45;
  if (!d->firstSeenMs) d->firstSeenMs = t - 90UL * 60000;
  d->lastSeenMs = t - 10UL * 60000; d->hits += 5;
  for (uint8_t p = 0; p < NPL; p++) {           // sightings 80/55/30 min ago
    PlaceStat* ps = nullptr;
    for (auto& s : d->stats) if (!s.live) { ps = &s; break; }
    if (!ps) return false;
    memset(ps, 0, sizeof(*ps));
    ps->live = true; ps->place = made[p];
    ps->firstMs = t - (uint32_t)(80 - p * 25) * 60000UL;
    ps->lastMs  = t - (uint32_t)(60 - p * 25) * 60000UL;
    ps->bestRssi = -45 - p * 3;
  }
  return true;
}
