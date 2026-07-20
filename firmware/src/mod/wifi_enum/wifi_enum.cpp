// mod/wifi_enum — WiFi AP enumeration + deauth/disassoc flood detection (ARCHITECTURE §2.2).
// In:  promiscuous mgmt frames from core/rx (the shared Core-0 pump).
// Out: EVT_OBSERVATION{OBS_WIFI_AP} (novel-or-changed only, rate-limited) and
//      EVT_OBSERVATION{OBS_ANOMALY} when a deauth/disassoc flood is seen (rate-limited).
// Radio: requests RADIO_WIFI_PROMISC and channel-HOPS by advancing its lease channel
// each slice. Dedup table lives in PSRAM. Remove this file + its registry line and AP
// observations (and flood detection) simply stop; nothing else references it.
//
// Why the deauth detector rides here rather than in its own module: core/rx allows exactly ONE
// modal consumer of the frame ring (a second draining task would steal frames, not copy them),
// and this module is that consumer. The mgmt filter already delivers deauth (0xC0) / disassoc
// (0xA0) frames to the same ring, so we inspect them in the same drain. It can graduate to a
// standalone module if core/rx ever gains a frame fan-out / tap mechanism.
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
// The radio gives WiFi one slice per superframe cycle, so a flat 1..11 sweep only revisits
// any given channel every ~11 cycles — networks on far channels appear slowly. Real 2.4 GHz
// APs cluster on the non-overlapping channels 1/6/11, so we sample those on every other hop
// and dip through the overlap channels in between. Common networks now show up within a hop
// or two (~3x faster revisit of the busy channels) while the whole band is still covered.
static const uint8_t HOP[] = { 1, 2, 6, 3, 11, 4, 1, 5, 6, 7, 11, 8, 1, 9, 6, 10, 11 };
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

// ---- Deauth/disassoc flood detector. A handful of deauths is normal (a client roaming); a
// flood is not. We count deauth (fc 0xC0) + disassoc (fc 0xA0) frames in a sliding window and,
// when the rate crosses the threshold, emit ONE rate-limited OBS_ANOMALY. That drives vpet
// Alertness (mood → ALERT/FIERCE), ships to the phone as a ⚠️ anomaly, and gossips to the swarm.
//
// Fingerprint: within the window we also track the number of DISTINCT spoofed transmitter MACs
// (addr2) and the deauth-vs-disassoc mix. One source ≈ a targeted attack on/using one AP; many
// sources ≈ a band-wide carpet spoof (e.g. a Marauder cycling spoofed BSSIDs). Both ride the
// anomaly to the phone so the Alerts dashboard can classify the attack, not just count it.
#define DEAUTH_WIN_MS     1000    // sliding count window
#define DEAUTH_FLOOD_N    6       // >= this many deauth/disassoc in one window = flood
#define ANOM_COOLDOWN_MS  2000    // emit at most one anomaly this often while a flood persists
#define DW_SRC_MAX        32      // distinct-source table cap; more just reads as "carpet spoof"
static uint32_t s_dw_start, s_dw_count, s_last_anom_ms, s_flood_count;
static uint16_t s_dw_deauth, s_dw_disassoc;             // per-window subtype mix
static uint8_t  s_dw_src[DW_SRC_MAX][6];                // distinct addr2 seen this window
static uint8_t  s_dw_src_n;

// Add addr2 to this window's distinct-source set (deduped, capped). Cheap linear scan — the
// set is tiny and only touched during an active flood.
static void dw_track_src(const uint8_t* a2) {
  for (uint8_t i = 0; i < s_dw_src_n; i++)
    if (memcmp(s_dw_src[i], a2, 6) == 0) return;        // already counted
  if (s_dw_src_n < DW_SRC_MAX) memcpy(s_dw_src[s_dw_src_n++], a2, 6);
}

static void deauth_watch(const rx_frame_t* f) {
  uint8_t fc = f->buf[0];
  if (fc != 0xC0 && fc != 0xA0) return;                 // only deauth / disassoc
  uint32_t now = millis();
  if (now - s_dw_start > DEAUTH_WIN_MS) {                // new window → reset counters + set
    s_dw_start = now; s_dw_count = 0;
    s_dw_deauth = 0; s_dw_disassoc = 0; s_dw_src_n = 0;
  }
  s_dw_count++;
  if (fc == 0xC0) s_dw_deauth++; else s_dw_disassoc++;
  if (f->len >= 16) dw_track_src(&f->buf[10]);          // addr2 = transmitter (spoofed AP)
  if (s_dw_count < DEAUTH_FLOOD_N) return;              // below flood threshold
  if (now - s_last_anom_ms < ANOM_COOLDOWN_MS) return;  // rate-limit the alert
  s_last_anom_ms = now;
  s_flood_count++;
  bee_observation_t o;
  memset(&o, 0, sizeof(o));
  o.kind = OBS_ANOMALY;
  o.channel = f->channel;
  o.rssi = f->rssi;
  o.ts_ms = now;
  if (f->len >= 16) memcpy(o.mac, &f->buf[10], 6);      // representative spoofed transmitter
  o.flags = s_dw_count > 0xFFFF ? 0xFFFF : (uint16_t)s_dw_count;   // carry flood intensity
  o.anom.subtype = (s_dw_disassoc > s_dw_deauth) ? ANOM_DISASSOC : ANOM_DEAUTH;
  o.anom.sources = s_dw_src_n;
  evt_t e = {};
  e.topic = TOPIC_OBSERVATION;
  e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  ESP_LOGW(TAG, "DEAUTH FLOOD ch=%u rssi=%d %s src=%02x:%02x:%02x:%02x:%02x:%02x "
                "(%u in window, %u distinct src)",
           o.channel, o.rssi, o.anom.subtype == ANOM_DISASSOC ? "disassoc" : "deauth",
           o.mac[0], o.mac[1], o.mac[2], o.mac[3], o.mac[4], o.mac[5],
           (unsigned)s_dw_count, (unsigned)s_dw_src_n);
}

static void enum_task(void*) {
  QueueHandle_t q = rx_ring();
  rx_frame_t f;
  for (;;) {
    if (xQueueReceive(q, &f, portMAX_DELAY) != pdTRUE) continue;
    deauth_watch(&f);                                    // flag deauth/disassoc floods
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
  cJSON_AddNumberToObject(j, "floods", s_flood_count);
  cJSON_AddNumberToObject(j, "rx_drop", rx_dropped());
  return j;
}

extern const bee_module_t mod_wifi_enum;
const bee_module_t mod_wifi_enum = {
  "wifi_enum",
  CAP_RADIO_WIFI | CAP_USES_PSRAM,
  enum_init, enum_start, enum_stop, nullptr, enum_status,
};
