// mod/persist/persist_classify — identifier-stability tier for the persistence engine.
// How trustworthy a device's advertised address is as a stable identity for persistence:
//   TIER_STABLE     — a real vendor OUI / BLE public address; persistence across time+place is real.
//   TIER_TRACKER    — a known tracker payload (AirTag/Find My/…); the rotating address is
//                     irrelevant because the payload betrays it, and a tracker tailing you IS the threat.
//   TIER_RANDOMIZED — a randomized/rotating address (WiFi locally-administered, BLE RPA) with no
//                     tracker signature; cannot be tracked reliably across rotation → informational only.
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum persist_tier_t : uint8_t { TIER_RANDOMIZED = 0, TIER_STABLE = 1, TIER_TRACKER = 2 };

// True when the WiFi MAC's locally-administered bit (0x02 of octet 0) is set — a randomized
// / software address, not a globally-unique vendor OUI.
bool persist_mac_is_random(const uint8_t mac[6]);

persist_tier_t persist_classify_wifi(const uint8_t mac[6]);
persist_tier_t persist_classify_ble(const uint8_t addr[6], bool is_tracker);
