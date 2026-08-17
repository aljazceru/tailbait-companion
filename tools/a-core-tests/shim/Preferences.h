// Host test shim for <Preferences.h> — RAM-backed stand-in for the exact
// Arduino Preferences API subset used by src/brain.cpp (whitelist bytes +
// placeSim float). Not persisted across runs; enough to test the logic.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

class Preferences {
public:
  void begin(const char*, bool) {}
  void end() {}
  size_t putBytes(const char* k, const void* v, size_t len) {
    Ent& e = ent(k);
    memcpy(e.b, v, len);
    e.len = (uint16_t)len;
    e.isFloat = false;
    return len;
  }
  size_t getBytesLength(const char* k) { return ent(k).len; }
  size_t getBytes(const char* k, void* v, size_t len) {
    Ent& e = ent(k);
    size_t n = e.len < len ? e.len : len;
    memcpy(v, e.b, n);
    return n;
  }
  void putFloat(const char* k, float v) {
    Ent& e = ent(k);
    e.f = v;
    e.isFloat = true;
  }
  float getFloat(const char* k, float d) { return ent(k).isFloat ? ent(k).f : d; }
private:
  struct Ent { uint16_t len = 0; bool isFloat = false; float f = 0; uint8_t b[256] = {}; };
  static Ent& ent(const char* k) {
    static Ent ents[8];
    static char keys[8][24];
    static int n = 0;
    for (int i = 0; i < n; i++)
      if (strcmp(keys[i], k) == 0) return ents[i];
    if (n < 8) {
      snprintf(keys[n], sizeof(keys[n]), "%s", k);
      return ents[n++];
    }
    return ents[0];   // more than 8 keys never happens in this codebase
  }
};
