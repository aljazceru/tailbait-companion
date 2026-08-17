// Host implementations of the util.h functions src/brain.cpp links against
// (the real src/util.cpp is Arduino-bound via Serial; brain needs none of
// that). jout() prefixes lines so events are visually separable from CHECKs.
#include "Arduino.h"
#include "util.h"
#include <stdio.h>

uint32_t g_hostMillis = 1000;   // fake clock; tests advance this explicitly

uint32_t millis() { return g_hostMillis; }

void hexMac(const uint8_t* m, char* out, size_t n) {
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X",
           m[0], m[1], m[2], m[3], m[4], m[5]);
}

bool macEq(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }

float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

void jout(const String& s) { printf("| %s\n", s.c_str()); }
