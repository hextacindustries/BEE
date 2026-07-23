#include "mod/persist/persist_table.h"

static persist_dev_t* s_slots = nullptr;
static uint16_t       s_cap   = 0;

void persist_table_init(persist_dev_t* slots, uint16_t cap) {
  s_slots = slots;
  s_cap = cap;
  memset(slots, 0, sizeof(persist_dev_t) * cap);
}

// Advance the rolling window bitmap so bit0 tracks the current 5-minute window.
static void roll_windows(persist_dev_t* d, uint32_t now_ms) {
  while (now_ms - d->win_base_ms >= PERSIST_WINDOW_MS) {
    d->win_mask = (uint8_t)((d->win_mask << 1) & ((1u << PERSIST_WINDOWS) - 1));
    d->win_base_ms += PERSIST_WINDOW_MS;
  }
}

persist_dev_t* persist_table_touch(const uint8_t mac[6], uint8_t tier, uint8_t loc_id,
                                   int8_t rssi, uint32_t now_ms) {
  persist_dev_t* free_slot = nullptr;
  persist_dev_t* lru = nullptr;
  for (uint16_t i = 0; i < s_cap; i++) {
    persist_dev_t* d = &s_slots[i];
    if (!d->used) {
      if (!free_slot) free_slot = d;
      continue;
    }
    if (memcmp(d->mac, mac, 6) == 0) {
      roll_windows(d, now_ms);
      d->win_mask |= 1u;
      d->last_ms = now_ms;
      d->tier = tier;
      if (loc_id < 16) d->loc_mask |= (uint16_t)(1u << loc_id);
      if (rssi > d->peak_rssi) d->peak_rssi = rssi;
      return d;
    }
    if (!lru || d->last_ms < lru->last_ms) lru = d;
  }
  persist_dev_t* d = free_slot ? free_slot : lru;  // evict LRU when full
  memset(d, 0, sizeof(*d));
  memcpy(d->mac, mac, 6);
  d->used = true;
  d->tier = tier;
  d->first_ms = d->last_ms = d->win_base_ms = now_ms;
  d->win_mask = 1u;
  d->peak_rssi = rssi;
  if (loc_id < 16) d->loc_mask = (uint16_t)(1u << loc_id);
  return d;
}

uint8_t persist_window_count(const persist_dev_t* d, uint32_t now_ms) {
  persist_dev_t tmp = *d;
  roll_windows(&tmp, now_ms);
  uint8_t n = 0, m = tmp.win_mask;
  while (m) { n += (m & 1u); m >>= 1; }
  return n;
}

uint8_t persist_location_count(const persist_dev_t* d) {
  uint8_t n = 0;
  uint16_t m = d->loc_mask;
  while (m) { n += (m & 1u); m >>= 1; }
  return n;
}
