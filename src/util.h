#pragma once
#include <Arduino.h>
#include <stdint.h>
#include <stddef.h>

/** Format MAC bytes as "AA:BB:CC:DD:EE:FF". */
void hexMac(const uint8_t* m, char* out, size_t n);

/** Compare 6-byte MACs. */
bool macEq(const uint8_t* a, const uint8_t* b);

/** Clamp to [0,1]. */
float clamp01(float v);

/** Emit one JSON event line on serial. */
void jout(const String& s);

/** djb2-ish 16-bit hash (shadow identity keys). */
uint16_t hashBuf(const uint8_t* s, uint8_t len);

/**
 * Iterate 802.11 Information Elements to find the SSID IE (id 0x00).
 * @param ies      pointer to first IE
 * @param iesLen   total bytes of IE space
 * @param ssidLen  out: SSID length
 * @return pointer to SSID bytes, or nullptr if absent/invalid
 */
const uint8_t* findSsidIe(const uint8_t* ies, uint16_t iesLen, uint8_t& ssidLen);

/**
 * Extract the DS Parameter Set IE (id 0x03) channel — the frame's TRUE
 * channel, vs the sniffer's current hop channel (adjacent-channel frames
 * are received while tuned elsewhere). Falls back to dflt when absent.
 */
uint8_t findDsChannelIe(const uint8_t* ies, uint16_t iesLen, uint8_t dflt);

/**
 * Simple per-MAC rate gate used to throttle the companion record stream.
 * Keeps a small MAC->lastMs table; entries too old are replaced.
 */
class RateGate {
public:
    RateGate(uint32_t intervalMs, size_t capacity);
    ~RateGate();
    /** @return true if this MAC may pass now (and records the pass). */
    bool allow(const uint8_t* mac, uint32_t nowMs);
private:
    struct Ent { uint8_t mac[6]; uint32_t lastMs; bool used; };
    uint32_t _interval;
    size_t   _cap;
    Ent*     _ents;
};
