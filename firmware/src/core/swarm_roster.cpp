#include "core/swarm_roster.h"
#include "freertos/FreeRTOS.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "nvs.h"
#include <string.h>

static const char* TAG = "swarm_roster";

// Distinct swarm chips we track (self + peers). A DEFCON swarm is ~50 units; 64 leaves
// headroom. Append-only: entries are never removed (a member that walks away just goes
// quiet — still ours). Overflow past the cap simply stops learning new members (they'd be
// reported as discoveries, the pre-filter behaviour — degrades gracefully, never crashes).
#define ROSTER_CAP 64
#define ROSTER_NS  "roster"        // NVS namespace (config uses "bee"; keep ours separate)
#define ROSTER_KEY "bases"         // blob = count * 6 base-MAC bytes

static uint8_t          s_base[ROSTER_CAP][6];   // each = a chip's base MAC, low two bits masked
static volatile uint8_t s_count;
static portMUX_TYPE     s_mux = portMUX_INITIALIZER_UNLOCKED;

// Mask any interface MAC down to its chip base (STA). See header: Espressif keeps the base
// aligned to a multiple of 4, so AP/BT/ETH (base+1/+2/+3) share these top 46 bits.
static inline void base_of(const uint8_t in[6], uint8_t out[6]) {
  memcpy(out, in, 6);
  out[5] &= 0xFC;
}

static bool find_locked(const uint8_t base[6]) {
  for (uint8_t i = 0; i < s_count; i++)
    if (memcmp(s_base[i], base, 6) == 0) return true;
  return false;
}

// Append a base if new. Returns true when it was actually added (caller decides whether to
// persist / log — neither is done here so this is safe to call from a bulk NVS load).
static bool add_base(const uint8_t base[6]) {
  bool added = false;
  portENTER_CRITICAL(&s_mux);
  if (!find_locked(base) && s_count < ROSTER_CAP) {
    memcpy(s_base[s_count], base, 6);
    s_count++;
    added = true;
  }
  portEXIT_CRITICAL(&s_mux);
  return added;
}

// Snapshot the set under the lock, then write NVS OUTSIDE it (flash I/O must never run with
// interrupts disabled). Rewrites the whole blob — tiny (<=384 B) and only when membership
// grows, which stops once the swarm is discovered, so flash wear is a non-issue.
static void persist(void) {
  uint8_t buf[ROSTER_CAP * 6];
  uint8_t n;
  portENTER_CRITICAL(&s_mux);
  n = s_count;
  memcpy(buf, s_base, (size_t)n * 6);
  portEXIT_CRITICAL(&s_mux);

  nvs_handle_t h;
  if (nvs_open(ROSTER_NS, NVS_READWRITE, &h) != ESP_OK) return;
  if (nvs_set_blob(h, ROSTER_KEY, buf, (size_t)n * 6) == ESP_OK) nvs_commit(h);
  nvs_close(h);
}

// Reload previously-known members at boot — this is what closes the cold-start race: a unit
// that has ever seen the swarm knows its members immediately, before ble_scan can observe a
// sibling's advertisement and mis-report it in the seconds before its first gossip arrives.
static void load(void) {
  nvs_handle_t h;
  if (nvs_open(ROSTER_NS, NVS_READONLY, &h) != ESP_OK) return;   // absent on first-ever boot
  size_t sz = 0;
  if (nvs_get_blob(h, ROSTER_KEY, nullptr, &sz) == ESP_OK &&
      sz > 0 && sz % 6 == 0 && sz <= ROSTER_CAP * 6) {
    uint8_t buf[ROSTER_CAP * 6];
    if (nvs_get_blob(h, ROSTER_KEY, buf, &sz) == ESP_OK) {
      for (size_t i = 0; i < sz; i += 6) add_base(&buf[i]);      // bulk add, no per-entry persist
      ESP_LOGI(TAG, "loaded %u swarm member(s) from NVS", (unsigned)(sz / 6));
    }
  }
  nvs_close(h);
}

void swarm_roster_learn(const uint8_t mac[6]) {
  uint8_t base[6];
  base_of(mac, base);
  if (!add_base(base)) return;                                   // already known — nothing to do
  // Log + persist OUTSIDE any critical section (both do I/O). Persist so the next reboot
  // starts already knowing this member.
  ESP_LOGI(TAG, "swarm member %02x:%02x:%02x:%02x:%02x:%02x (now %u known)",
           base[0], base[1], base[2], base[3], base[4], base[5], swarm_roster_count());
  persist();
}

bool swarm_roster_contains(const uint8_t mac[6]) {
  uint8_t base[6];
  base_of(mac, base);
  portENTER_CRITICAL(&s_mux);
  bool hit = find_locked(base);
  portEXIT_CRITICAL(&s_mux);
  return hit;
}

void swarm_roster_init(void) {
  portENTER_CRITICAL(&s_mux);
  s_count = 0;
  portEXIT_CRITICAL(&s_mux);

  load();   // known swarm first, so we're warm before ble_scan starts publishing

  // Seed self so we never report our own advertisements. WiFi must be initialised by now
  // (main calls this after radio_init); gossip_init re-seeds self as a belt-and-suspenders.
  uint8_t mac[6] = {0};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK) {
    swarm_roster_learn(mac);   // adds + persists only if self wasn't already stored
  } else {
    ESP_LOGW(TAG, "init: esp_wifi_get_mac not ready — self seeded later by gossip_init");
  }
}

uint8_t swarm_roster_count(void) { return s_count; }
