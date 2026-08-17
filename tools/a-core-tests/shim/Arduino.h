// Host test shim for Arduino.h — ONLY what src/brain.cpp (+ util.h) need.
// Deliberately free of any C++ standard-library headers: this environment
// has a C++ compiler (cc1plus) but no libstdc++ headers installed.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

// Fake clock, driven by the test driver (util_host.cpp owns the storage).
extern uint32_t g_hostMillis;
uint32_t millis();

// Truncating, buffer-backed stand-in for Arduino String. Supports the
// construction/concatenation subset used by brain.cpp's jout() events.
class String {
public:
  String() { buf[0] = '\0'; }
  String(const char* s) { set(s); }
  String(int v)          { snprintf(buf, sizeof(buf), "%d", v); }
  String(unsigned int v) { snprintf(buf, sizeof(buf), "%u", v); }
  String(float v, int dec = 2) { snprintf(buf, sizeof(buf), "%.*f", dec, v); }
  const char* c_str() const { return buf; }
  unsigned int length() const { return (unsigned int)strlen(buf); }
  String& operator+=(const char* s) { append(s); return *this; }
  String& operator+=(const String& s) { append(s.buf); return *this; }
private:
  void set(const char* s) {
    if (!s) { buf[0] = '\0'; return; }
    snprintf(buf, sizeof(buf), "%s", s);
  }
  void append(const char* s) {
    if (!s) return;
    size_t l = strlen(buf);
    if (l < sizeof(buf) - 1) snprintf(buf + l, sizeof(buf) - l, "%s", s);
  }
  char buf[192];
};
inline String operator+(const String& a, const String& b) { String r(a); r += b; return r; }
inline String operator+(const String& a, const char* b) { String r(a); r += b; return r; }
inline String operator+(const char* a, const String& b) { String r(a); r += b; return r; }
