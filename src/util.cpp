#include "util.h"

void hexMac(const uint8_t* m, char* out, size_t n) {
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X",
           m[0], m[1], m[2], m[3], m[4], m[5]);
}

bool macEq(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }

float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

void jout(const String& s) { Serial.println(s); }

uint16_t hashBuf(const uint8_t* s, uint8_t len) {
  uint16_t h = 5381;
  for (uint8_t i = 0; i < len; i++) h = (uint16_t)((h * 33) ^ s[i]);
  return h;
}

const uint8_t* findSsidIe(const uint8_t* ies, uint16_t iesLen, uint8_t& ssidLen) {
  uint16_t i = 0;
  while (i + 2 <= iesLen) {
    uint8_t id = ies[i], len = ies[i + 1];
    if (i + 2 + len > iesLen) break;  // malformed, stop
    if (id == 0x00) { ssidLen = len; return ies + i + 2; }
    i += 2 + len;
  }
  ssidLen = 0;
  return nullptr;
}

uint8_t findDsChannelIe(const uint8_t* ies, uint16_t iesLen, uint8_t dflt) {
  uint16_t i = 0;
  while (i + 2 <= iesLen) {
    uint8_t id = ies[i], len = ies[i + 1];
    if (i + 2 + len > iesLen) break;
    if (id == 0x03 && len >= 1) return ies[i + 2];
    i += 2 + len;
  }
  return dflt;
}

RateGate::RateGate(uint32_t intervalMs, size_t capacity)
    : _interval(intervalMs), _cap(capacity), _ents(new Ent[capacity]()) {}

RateGate::~RateGate() { delete[] _ents; }

bool RateGate::allow(const uint8_t* mac, uint32_t nowMs) {
  size_t freeSlot = _cap;      // first never-used slot
  size_t oldest = 0;
  for (size_t i = 0; i < _cap; i++) {
    if (!_ents[i].used) { if (freeSlot == _cap) freeSlot = i; continue; }
    if (macEq(_ents[i].mac, mac)) {
      if (nowMs - _ents[i].lastMs < _interval) return false;
      _ents[i].lastMs = nowMs;
      return true;
    }
    if (_ents[i].lastMs < _ents[oldest].lastMs) oldest = i;
  }
  size_t slot = (freeSlot < _cap) ? freeSlot : oldest;
  _ents[slot].used = true;
  memcpy(_ents[slot].mac, mac, 6);
  _ents[slot].lastMs = nowMs;
  return true;
}
