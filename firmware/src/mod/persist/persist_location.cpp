#include "mod/persist/persist_location.h"

void persist_locator_init(persist_locator_t* L) { memset(L, 0, sizeof(*L)); }

static bool has_bssid(const uint8_t (*set)[6], uint8_t n, const uint8_t* b) {
  for (uint8_t i = 0; i < n; i++)
    if (memcmp(set[i], b, 6) == 0) return true;
  return false;
}

// Jaccard similarity of the previous vs. new AP set; below 0.5 == "moved" => new location id.
uint8_t persist_locator_update(persist_locator_t* L, const uint8_t (*bssids)[6], uint8_t n) {
  if (n > 8) n = 8;
  uint8_t inter = 0;
  for (uint8_t i = 0; i < n; i++)
    if (has_bssid(L->cur, L->cur_n, bssids[i])) inter++;
  uint8_t uni = (uint8_t)(L->cur_n + n - inter);
  bool moved = (L->cur_n > 0) && (uni == 0 || (uint16_t)(inter * 2) < uni); // similarity < 0.5
  if (moved) L->loc_id = (uint8_t)((L->loc_id + 1) & 0x0F);  // 16 rolling location ids
  memcpy(L->cur, bssids, sizeof(uint8_t) * 6 * n);
  L->cur_n = n;
  return L->loc_id;
}
