/**
 * BLE client scan (tracker fingerprinting) + raw adv forwarding to link.
 * NimBLE stack is initialized by clink::begin() at boot; this module only
 * starts/stops the scan per the phase scheduler.
 */
#pragma once
#include <stdint.h>

namespace ble {

/** Start a scan for the PH_BLE phase duration (non-blocking). */
void startScan();

/** Stop any running scan (safe if not running). */
void stopScan();

}  // namespace ble
