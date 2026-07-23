// mod/persist/persist_location — coarse "location" for the persistence engine without GPS.
// A location is the set of nearby WiFi AP BSSIDs (from wifi_enum). When that set changes
// substantially (Jaccard similarity below 0.5), the operator has moved, and a new rolling
// location id is issued. A device seen under two distinct location ids is location-persistent.
// Pure logic — host-unit-tested.
#pragma once
#include <stdint.h>
#include <string.h>

struct persist_locator_t {
  uint8_t cur[8][6];  // current ambient AP-BSSID snapshot (cap 8)
  uint8_t cur_n;
  uint8_t loc_id;     // current location id (0..15, rolling)
};

void    persist_locator_init(persist_locator_t* L);
// Feed the currently-visible AP BSSID set. Returns the current location id, incrementing it
// when the set has changed enough (Jaccard similarity < 0.5) to count as a new place.
uint8_t persist_locator_update(persist_locator_t* L, const uint8_t (*bssids)[6], uint8_t n);
