#include "core/swarm_roster.h"
#include "freertos/FreeRTOS.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include <string.h>

static const char* TAG = "swarm_roster";

// Distinct swarm chips we track (self + peers). A DEFCON swarm is ~50 units; 64 leaves
// headroom. Append-only: entries are never removed (a member that walks away just goes
// quiet — still ours). Overflow past the cap simply stops learning new members (they'd be
// reported as discoveries, the pre-filter behaviour — degrades gracefully, never crashes).
#define ROSTER_CAP 64

static uint8_t        s_base[ROSTER_CAP][6];   // each = a chip's base MAC, low two bits masked
static volatile uint8_t s_count;
static portMUX_TYPE   s_mux = portMUX_INITIALIZER_UNLOCKED;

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

void swarm_roster_learn(const uint8_t mac[6]) {
  uint8_t base[6];
  base_of(mac, base);
  bool added = false;
  uint8_t n;
  portENTER_CRITICAL(&s_mux);
  if (!find_locked(base) && s_count < ROSTER_CAP) {
    memcpy(s_base[s_count], base, 6);
    s_count++;
    added = true;
  }
  n = s_count;
  portEXIT_CRITICAL(&s_mux);
  // Log OUTSIDE the critical section — ESP_LOG does UART I/O; never with interrupts disabled.
  if (added)
    ESP_LOGI(TAG, "swarm member %02x:%02x:%02x:%02x:%02x:%02x (now %u known)",
             base[0], base[1], base[2], base[3], base[4], base[5], n);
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
  // Seed self so we never report our own advertisements. WiFi must be initialised by now
  // (main calls this after radio_init); gossip_init re-seeds self as a belt-and-suspenders
  // in case the driver wasn't ready here.
  uint8_t mac[6] = {0};
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK) {
    swarm_roster_learn(mac);
  } else {
    ESP_LOGW(TAG, "init: esp_wifi_get_mac not ready — self seeded later by gossip_init");
  }
}

uint8_t swarm_roster_count(void) { return s_count; }
