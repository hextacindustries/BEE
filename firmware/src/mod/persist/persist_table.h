// mod/persist/persist_table — the rolling presence table for the persistence engine.
// One entry per recently-seen device; tracks a 4-window (5 min each) rolling presence bitmap
// (time-persistence) and a 16-bit location bitmap (location-persistence). Pure logic — no
// PSRAM/FreeRTOS deps here so it host-unit-tests; the module allocates the slot array in PSRAM.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define PERSIST_WINDOW_MS 300000u  // 5-minute rolling window
#define PERSIST_WINDOWS   4        // last 20 minutes

struct persist_dev_t {
  uint8_t  mac[6];
  uint8_t  tier;         // persist_tier_t
  uint16_t loc_mask;     // bit i set = seen at location id i (0..15)
  uint32_t first_ms;
  uint32_t last_ms;
  uint8_t  win_mask;     // rolling PERSIST_WINDOWS-window bitmap, bit0 = current window
  uint32_t win_base_ms;  // start time of the current window (bit0)
  int8_t   peak_rssi;
  uint32_t alerted_ms;   // last time an OBS_SHADOW was emitted for this device (0 = never) — dedup
  bool     used;
};

void           persist_table_init(persist_dev_t* slots, uint16_t cap);
// Upsert the device: refresh its current window, record the location bit, keep peak RSSI.
// Evicts the least-recently-seen entry when the table is full. Returns the (stable) slot.
persist_dev_t* persist_table_touch(const uint8_t mac[6], uint8_t tier, uint8_t loc_id,
                                   int8_t rssi, uint32_t now_ms);
uint8_t        persist_window_count(const persist_dev_t* d, uint32_t now_ms);   // 0..PERSIST_WINDOWS
uint8_t        persist_location_count(const persist_dev_t* d);                  // popcount(loc_mask)
