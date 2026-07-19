// mod/wifi_enum — WiFi AP enumeration (ARCHITECTURE §2.2).
// In:  promiscuous mgmt frames from core/rx (the shared Core-0 pump).
// Out: EVT_OBSERVATION{OBS_WIFI_AP}, novel-or-changed only (rate-limited).
// Radio: requests RADIO_WIFI_PROMISC and channel-HOPS by advancing its lease channel
// each slice. Dedup table lives in PSRAM. Remove this file + its registry line and AP
// observations simply stop; nothing else references it.
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/radio.h"
#include "core/rx.h"
#include <string.h>

static const char* TAG = "wifi_enum";

// ---- Channel hop set. Mesh returns home every cycle (radio superframe), so we can
// sweep the full 2.4 GHz band across successive WiFi slices without breaking the swarm.
static const uint8_t HOP[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static volatile uint8_t s_hop_i;
static lease_id_t s_lease = RADIO_LEASE_INVALID;
static TaskHandle_t s_task;

// ---- AP dedup table (PSRAM). Open-addressing, MAC-keyed, touched only by enum_task
// (single consumer) so no lock. LRU eviction on full is v1.1; MVP drops on saturation.
#define AP_CAP        2048            // power of two; ~96 KB PSRAM
#define AP_REFRESH_MS 30000           // re-publish a still-present AP at most this often
typedef struct {
  bool     used;
  uint8_t  mac[6];
  int8_t   rssi;
  uint8_t  channel;
  uint16_t flags;
  uint32_t last_ms;
  char     ssid[33];
} ap_ent_t;
static ap_ent_t* s_tab;
static uint32_t  s_ap_count;
static uint32_t  s_pub_count;

static uint32_t machash(const uint8_t* m) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < 6; i++) { h ^= m[i]; h *= 16777619u; }
  return h;
}

// Returns true when the caller should publish this observation (novel AP, SSID just
// revealed by a beacon after hidden probe-resp, or refresh interval elapsed).
static bool table_upsert(const bee_observation_t* o) {
  uint32_t start = machash(o->mac) & (AP_CAP - 1);
  for (uint32_t i = 0; i < AP_CAP; i++) {
    ap_ent_t* e = &s_tab[(start + i) & (AP_CAP - 1)];
    if (!e->used) {
      e->used = true;
      memcpy(e->mac, o->mac, 6);
      e->rssi = o->rssi; e->channel = o->channel; e->flags = o->flags;
      strncpy(e->ssid, o->wifi_ap.ssid, 32); e->ssid[32] = 0;
      e->last_ms = o->ts_ms;
      s_ap_count++;
      return true;                                        // novel
    }
    if (memcmp(e->mac, o->mac, 6) == 0) {
      bool learned = (e->ssid[0] == 0 && o->wifi_ap.ssid[0] != 0);
      bool refresh = (o->ts_ms - e->last_ms) > AP_REFRESH_MS;
      e->rssi = o->rssi; e->channel = o->channel; e->flags = o->flags; e->last_ms = o->ts_ms;
      if (learned) { strncpy(e->ssid, o->wifi_ap.ssid, 32); e->ssid[32] = 0; }
      return learned || refresh;
    }
  }
  return false;                                            // table full → drop
}

// Parse a beacon (0x80) or probe-response (0x50) into a canonical AP observation.
static bool parse_beacon(const rx_frame_t* f, bee_observation_t* o) {
  if (f->len < 36) return false;
  uint8_t ft = f->buf[0];
  if (ft != 0x80 && ft != 0x50) return false;
  memset(o, 0, sizeof(*o));
  o->kind = OBS_WIFI_AP;
  o->channel = f->channel;
  o->rssi = f->rssi;
  o->ts_ms = millis();
  memcpy(o->mac, &f->buf[16], 6);                          // addr3 = BSSID
  uint16_t cap = f->buf[34] | (f->buf[35] << 8);           // capability info
  if (cap & 0x0010) o->flags |= OBSF_ENCRYPTED;            // Privacy bit
  const uint8_t* p = &f->buf[36];                          // first tagged param
  const uint8_t* end = &f->buf[f->len];
  if (p + 2 <= end && p[0] == 0) {                         // SSID element (tag 0)
    uint8_t sl = p[1];
    if (sl > 32) sl = 32;
    if (p + 2 + sl <= end) {
      memcpy(o->wifi_ap.ssid, &p[2], sl);
      o->wifi_ap.ssid[sl] = 0;
      if (sl == 0) o->flags |= OBSF_HIDDEN;
    }
  } else {
    o->flags |= OBSF_HIDDEN;
  }
  return true;
}

static void enum_task(void*) {
  QueueHandle_t q = rx_ring();
  rx_frame_t f;
  for (;;) {
    if (xQueueReceive(q, &f, portMAX_DELAY) != pdTRUE) continue;
    bee_observation_t o;
    if (!parse_beacon(&f, &o)) continue;
    if (table_upsert(&o)) {
      evt_t e = {};
      e.topic = TOPIC_OBSERVATION;
      e.u.obs = o;
      bus_publish(TOPIC_OBSERVATION, &e);
      s_pub_count++;
    }
  }
}

// Runs on the radio task (Core 0) at slice start — keep it trivial: advance the hop
// cursor so the NEXT cycle sniffs a fresh channel. Radio applies it via the lease.
static void on_slice(radio_mode_t, uint8_t, uint32_t, void*) {
  s_hop_i = (s_hop_i + 1) % (sizeof(HOP) / sizeof(HOP[0]));
  radio_lease_set_channel(s_lease, HOP[s_hop_i]);
}

static bool enum_init(void) {
  s_tab = (ap_ent_t*)heap_caps_calloc(AP_CAP, sizeof(ap_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_tab) { ESP_LOGE(TAG, "PSRAM table alloc failed"); return false; }
  rx_init();
  xTaskCreatePinnedToCore(enum_task, "wifi_enum", 4096, NULL, 5, &s_task, 1);
  return true;
}

static void enum_start(void) {
  s_hop_i = 0;
  s_lease = radio_request(RADIO_WIFI_PROMISC, HOP[0], 0, 10, on_slice, NULL);
}

static void enum_stop(void) {
  if (s_lease != RADIO_LEASE_INVALID) { radio_release(s_lease); s_lease = RADIO_LEASE_INVALID; }
}

static cJSON* enum_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "aps", s_ap_count);
  cJSON_AddNumberToObject(j, "pub", s_pub_count);
  cJSON_AddNumberToObject(j, "rx_drop", rx_dropped());
  return j;
}

extern const bee_module_t mod_wifi_enum;
const bee_module_t mod_wifi_enum = {
  "wifi_enum",
  CAP_RADIO_WIFI | CAP_USES_PSRAM,
  enum_init, enum_start, enum_stop, nullptr, enum_status,
};
