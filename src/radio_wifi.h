/**
 * WiFi side: promiscuous sniffer (channel-hopping) + AP scan place fingerprint.
 */
#pragma once
#include <stdint.h>

namespace wifi {

/** Init + start the WiFi driver if needed (kept across cycles; no deinit). */
void ensureStarted();

/** Stop the driver (esp_wifi_stop; driver stays initialized for fast reuse). */
void stop();

/**
 * Promiscuous sniff for durMs, hopping SNIFF_CHANNELS with clink::dwellMs()
 * dwell. Captures probe requests, station data frames and beacons; feeds
 * local detection (brain) and the companion link.
 */
void sniff(uint32_t durMs);

/** Blocking AP scan -> place fingerprint -> findOrCreatePlace. */
void updatePlace();

}  // namespace wifi
