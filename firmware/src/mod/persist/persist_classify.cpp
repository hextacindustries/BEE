#include "mod/persist/persist_classify.h"

// A WiFi MAC with the locally-administered bit (0x02 of octet 0) set is a randomized/software
// address, untrustworthy for persistence. A cleared bit means a real vendor OUI.
bool persist_mac_is_random(const uint8_t mac[6]) { return (mac[0] & 0x02) != 0; }

persist_tier_t persist_classify_wifi(const uint8_t mac[6]) {
  return persist_mac_is_random(mac) ? TIER_RANDOMIZED : TIER_STABLE;
}

// BLE: a tracker signature wins regardless of address type (the payload betrays it, and a
// tracker following you IS the threat). Otherwise the top two bits of octet 0 give the BLE
// address type: 0b01 = Resolvable Private Address (rotates → random); anything else we treat
// as public / random-static (stable enough to persist on).
persist_tier_t persist_classify_ble(const uint8_t addr[6], bool is_tracker) {
  if (is_tracker) return TIER_TRACKER;
  bool rpa = (addr[0] & 0xC0) == 0x40;
  return rpa ? TIER_RANDOMIZED : TIER_STABLE;
}
