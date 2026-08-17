/**
 * BLE client scan (tracker fingerprinting) + raw adv forwarding to link.
 * NimBLE stack is initialized by clink::begin() at boot; this module only
 * starts/stops the scan per the phase scheduler.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace ble {

/**
 * Result of parsing Apple manufacturer data (see parseAppleMd).
 */
struct AppleParse {
  bool        isTracker;    // recognized as a tracker advertisement
  bool        separated;    // Find My: owner not in range (status bit 0x04)
  bool        useFmKey;     // fmKey[] valid (Find My pubkey fingerprint)
  uint8_t     fmKey[5];     // first 5 bytes of the Find My public key
  const char* typeLabel;    // "AirTag/FM" / "iBeacon", "" if unknown
};

/**
 * Pure Apple manufacturer-data parser (no NimBLE / radio state — testable
 * on the host, see tools/fake-airtag/test/).
 *
 * Layout (md INCLUDES the 2-byte company id, as reported by BLE stacks):
 *   md[0..1]  company id, little-endian (0x4C 0x00 = Apple)
 *   md[2]     type (0x12 = Find My offline finding; 0x02 = iBeacon)
 *   md[3]     length of the type-specific data (0x19 for Find My)
 *   md[4]     status byte — bit 2 (0x04) = separated from owner
 *   md[5..9]  first bytes of the rotating public key -> device fingerprint
 *
 * @return true if md is an Apple payload we recognize (fields filled in);
 *         false otherwise. Use AppleParse{} value-initialization.
 */
bool parseAppleMd(const uint8_t* md, size_t len, AppleParse& out);

/** Start a scan for the PH_BLE phase duration (non-blocking). */
void startScan();

/** Stop any running scan (safe if not running). */
void stopScan();

}  // namespace ble
