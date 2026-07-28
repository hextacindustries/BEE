// mod_idf/ble_scan_idf — BLE discovery / advertisement sniffing (ARCHITECTURE §2.5), pure-IDF
// NimBLE port of mod/ble_scan. Same passive-observer behaviour, dedup tables, tracker/rogue
// signatures (AirTag/Flipper/skimmer/Flock) and OBS_BLE_DEV / OBS_ANOMALY output as the
// dual-stack build — it just parses raw advertisement fields (ble_hs_adv_parse_fields) off the
// GAP disc event instead of NimBLEAdvertisedDevice, and shares the one controller via ble_host.
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "host/ble_gap.h"
#include "host/ble_hs_adv.h"
#include "mod_idf/ble_host.h"
#include "mod_idf/ble_scan.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/swarm_roster.h"

static const char* TAG = "ble_scan";

#define BLE_SCAN_INTERVAL 160
#define BLE_SCAN_WINDOW   96
#define DEV_CAP           512
#define DEV_REFRESH_MS    30000
#define BLE_OBS_GRACE_MS  3000
static uint32_t s_scan_start_ms;

static inline uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

typedef struct { bool used; uint8_t mac[6]; uint32_t last_ms; } dev_ent_t;
static dev_ent_t* s_tab;
static uint32_t s_seen, s_pub;
static volatile bool s_clear_req;
void ble_scan_request_clear(void) { s_clear_req = true; }

static uint32_t machash(const uint8_t* m) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < 6; i++) { h ^= m[i]; h *= 16777619u; }
  return h;
}
static bool table_upsert(const uint8_t* mac, uint32_t now) {
  uint32_t start = machash(mac) & (DEV_CAP - 1);
  int32_t  reclaim = -1;
  for (uint32_t i = 0; i < DEV_CAP; i++) {
    uint32_t idx = (start + i) & (DEV_CAP - 1);
    dev_ent_t* e = &s_tab[idx];
    if (!e->used) { if (reclaim < 0) reclaim = idx; break; }
    if (memcmp(e->mac, mac, 6) == 0) {
      if (now - e->last_ms < DEV_REFRESH_MS) return false;
      e->last_ms = now; return true;
    }
    if (reclaim < 0 && now - e->last_ms >= DEV_REFRESH_MS) reclaim = idx;
  }
  if (reclaim < 0) return false;
  dev_ent_t* e = &s_tab[reclaim];
  e->used = true; memcpy(e->mac, mac, 6); e->last_ms = now;
  return true;
}

// ---- tracker / rogue BLE sniffers (ARCHITECTURE §2.5) -----------------------
#define BLE_ANOM_SEEN_CAP   32
#define BLE_ANOM_REFRESH_MS 60000
typedef struct { bool used; uint8_t mac[6]; uint8_t subtype; uint32_t last_ms; } ble_seen_t;
static ble_seen_t s_ble_seen[BLE_ANOM_SEEN_CAP];
static uint32_t s_ble_anoms;

static bool ble_anom_should(const uint8_t* mac, uint8_t subtype, uint32_t now) {
  int free_i = -1, lru_i = 0; uint32_t lru = 0xFFFFFFFFu;
  for (int i = 0; i < BLE_ANOM_SEEN_CAP; i++) {
    ble_seen_t* s = &s_ble_seen[i];
    if (!s->used) { if (free_i < 0) free_i = i; continue; }
    if (s->subtype == subtype && memcmp(s->mac, mac, 6) == 0) {
      if (now - s->last_ms < BLE_ANOM_REFRESH_MS) return false;
      s->last_ms = now; return true;
    }
    if (s->last_ms < lru) { lru = s->last_ms; lru_i = i; }
  }
  ble_seen_t* s = &s_ble_seen[free_i >= 0 ? free_i : lru_i];
  s->used = true; memcpy(s->mac, mac, 6); s->subtype = subtype; s->last_ms = now;
  return true;
}
static void ble_anom_emit(uint8_t subtype, const uint8_t* mac, int8_t rssi) {
  uint32_t now = now_ms();
  if (!ble_anom_should(mac, subtype, now)) return;
  s_ble_anoms++;
  bee_observation_t o = {};
  o.kind = OBS_ANOMALY;
  memcpy(o.mac, mac, 6);
  o.rssi = rssi; o.channel = 0; o.ts_ms = now; o.flags = 0;
  o.anom.subtype = subtype; o.anom.sources = 0;
  evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  ESP_LOGW(TAG, "BLE SNIFF %s mac=%02x:%02x:%02x:%02x:%02x:%02x rssi=%d",
           subtype == ANOM_BLE_AIRTAG  ? "findmy/airtag" :
           subtype == ANOM_BLE_FLIPPER ? "flipper"       :
           subtype == ANOM_BLE_SKIMMER ? "skimmer" : "flock",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], rssi);
}

// Cheap Bluetooth serial/UART modules whose *stock* advertised name is a plausible card-skimmer
// signature. HC-03/05/06 are Bluetooth **Classic** (BR/EDR) SPP modules — the classic skimmer
// default — and a BLE-only scanner physically cannot see a real one (see tools/bee_classic_beacon
// for the proof); they're kept only for the rare BLE-named clone. HC-08 / HMSoft / BT05 / MLT-BT05
// / JDY-08 are the CC254x BLE UART bridges (HM-10 and its clones) a *BLE* skimmer would more
// likely use. Honesty caveats baked in: only HC-08 has any documented field tie to a real skimmer
// (Krebs, 2019), the rest are "plausible cheap BLE UART part" — and every one of these names is
// ALSO the factory default on countless hobby modules. So a match is a POSSIBLE skimmer module,
// not a confirmed one (the app headline says "SKIMMER MODULE?" for exactly this reason), and we
// deliberately match only the exact stock name — a deployed skimmer usually keeps the default,
// a real product almost always renames. Low-confidence heuristic by design.
static bool ble_name_is_skimmer_module(const uint8_t* name, uint8_t len) {
  static const char* const kNames[] = {
      "HC-03", "HC-05", "HC-06",                          // classic SPP (default skimmer name)
      "HC-08", "HMSoft", "BT05", "MLT-BT05", "JDY-08",    // BLE CC254x UART bridges / HM-10 clones
  };
  for (const char* n : kNames) {
    const size_t nl = strlen(n);
    if (len == nl && !memcmp(name, n, nl)) return true;
  }
  return false;
}

// Inspect one parsed advertisement for the sniffer signatures.
static void classify_ble(const struct ble_hs_adv_fields* f, const uint8_t* mac, int8_t rssi) {
  if (f->mfg_data && f->mfg_data_len >= 2) {
    const uint8_t* m = f->mfg_data;
    const uint8_t  n = f->mfg_data_len;
    const uint16_t cid = (uint16_t)m[0] | ((uint16_t)m[1] << 8);   // company ID (LE)
    if (cid == 0x004C) {                                           // Apple
      if (n >= 3 && m[2] == 0x12) ble_anom_emit(ANOM_BLE_AIRTAG, mac, rssi);
    } else if (cid == 0x0FBA) {                                    // Flipper Devices Inc.
      ble_anom_emit(ANOM_BLE_FLIPPER, mac, rssi);
    } else if (cid == 0x09C8) {                                    // XUNTONG (Flock Safety)
      bool tn = false;
      for (uint8_t i = 2; i + 1 < n; i++) if (m[i] == 'T' && m[i + 1] == 'N') { tn = true; break; }
      if (tn) ble_anom_emit(ANOM_BLE_FLOCK, mac, rssi);
    }
  }
  for (int i = 0; i < f->num_uuids16; i++) {
    uint16_t v = ble_uuid_u16(&f->uuids16[i].u);
    if (v == 0x3081 || v == 0x3082 || v == 0x3083) { ble_anom_emit(ANOM_BLE_FLIPPER, mac, rssi); break; }
  }
  if (f->name && f->name_len && ble_name_is_skimmer_module(f->name, f->name_len))
    ble_anom_emit(ANOM_BLE_SKIMMER, mac, rssi);
}

static void handle_report(const struct ble_gap_disc_desc* d) {
  if (s_clear_req) { if (s_tab) memset(s_tab, 0, sizeof(dev_ent_t) * DEV_CAP); s_clear_req = false; }
  s_seen++;
  // ble_addr_t.val is little-endian (LSB first); reverse to human MSB-first to match the
  // on-air MAC ordering wifi_enum uses.
  uint8_t mac[6];
  for (int i = 0; i < 6; i++) mac[i] = d->addr.val[5 - i];
  if (now_ms() - s_scan_start_ms < BLE_OBS_GRACE_MS) return;   // let the roster warm on first boot
  if (swarm_roster_contains(mac)) return;                      // never observe/warn on our own swarm

  struct ble_hs_adv_fields f = {};
  ble_hs_adv_parse_fields(&f, d->data, d->length_data);
  const int8_t rssi = d->rssi;
  classify_ble(&f, mac, rssi);
  if (!table_upsert(mac, now_ms())) return;

  bee_observation_t o = {};
  o.kind = OBS_BLE_DEV;
  memcpy(o.mac, mac, 6);
  o.rssi = rssi; o.channel = 0; o.ts_ms = now_ms();
  o.ble.appearance = f.appearance_is_present ? f.appearance : 0;
  if (f.name && f.name_len) {
    uint8_t nl = f.name_len > 29 ? 29 : f.name_len;
    memcpy(o.ble.name, f.name, nl); o.ble.name[nl] = 0;
  }
  evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  s_pub++;
}

static int disc_event(struct ble_gap_event* event, void* arg) {
  (void)arg;
  if (event->type == BLE_GAP_EVENT_DISC) handle_report(&event->disc);
  return 0;
}

static void start_scan(void) {
  s_scan_start_ms = now_ms();
  struct ble_gap_disc_params p = {};
  p.itvl = BLE_SCAN_INTERVAL;
  p.window = BLE_SCAN_WINDOW;
  p.passive = 1;                 // passive observer (no scan requests)
  p.filter_duplicates = 0;       // want repeats → track presence / refresh
  int rc = ble_gap_disc(ble_host_own_addr_type(), BLE_HS_FOREVER, &p, disc_event, NULL);
  if (rc != 0) ESP_LOGE(TAG, "ble_gap_disc rc=%d", rc);
  else ESP_LOGI(TAG, "passive scan running");
}

// ---- module vtable ----------------------------------------------------------
static bool ble_scan_init(void) {
  s_tab = (dev_ent_t*)heap_caps_calloc(DEV_CAP, sizeof(dev_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_tab) { ESP_LOGE(TAG, "PSRAM table alloc failed"); return false; }
  if (!ble_host_ensure_init()) { ESP_LOGE(TAG, "nimble host init failed"); return false; }
  ble_host_register_ready(start_scan);   // (re)start discovery on every controller sync
  return true;
}
static void ble_scan_start(void) {
  ble_host_start();                      // idempotent host-task launch (shared with ble_bridge)
}
static void ble_scan_stop(void) {
  if (ble_host_synced()) ble_gap_disc_cancel();
}
static cJSON* ble_scan_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "seen", s_seen);
  cJSON_AddNumberToObject(j, "pub",  s_pub);
  cJSON_AddNumberToObject(j, "sniffs", s_ble_anoms);
  return j;
}

extern const bee_module_t mod_ble_scan;
const bee_module_t mod_ble_scan = {
  "ble_scan",
  CAP_RADIO_BLE | CAP_USES_PSRAM,
  ble_scan_init, ble_scan_start, ble_scan_stop, nullptr, ble_scan_status,
};
