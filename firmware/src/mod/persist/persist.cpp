// mod/persist — the persistence ("Shadow Detection") engine (ARCHITECTURE / persistence spec).
// A pure Event-Bus citizen: it CONSUMES observations (WiFi STA, BLE devices, tracker-class BLE
// anomalies), classifies each device's identifier stability, and tracks it in a PSRAM rolling
// table across time windows and distinct locations. When a STABLE/TRACKER device crosses both
// the time- and location-persistence thresholds it PUBLISHES an OBS_SHADOW observation (which
// gossip carries to the swarm and ble_bridge notifies the phone). No radio of its own.
//
// "Location" has two sources here: the local AP-fingerprint (the set of nearby AP BSSIDs from
// wifi_enum — a substantial change means we moved, persist_location.*) and the swarm — a peer's
// sighting (origin_id != 0) is a genuinely distinct vantage point. A device seen locally AND by
// a peer is location-persistent even while stationary. Swarm siblings are never flagged.
//
// Honest scope: randomized identifiers (WiFi locally-administered, BLE RPA without a tracker
// payload) are TIER_RANDOMIZED and never raise a headline — only trackers and stable-ID gear do.
#include <Arduino.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/swarm_roster.h"
#include "mod/persist/persist_classify.h"
#include "mod/persist/persist_table.h"
#include "mod/persist/persist_location.h"

static const char* TAG = "persist";

// ---- tunables (start points; tune against the soak-test noise floor) --------
#define PERSIST_TABLE_CAP     1024      // devices tracked before LRU eviction (PSRAM)
#define SHADOW_MIN_WINDOWS    3         // >= this many 5-min windows (time-persistence)
#define SHADOW_MIN_LOCATIONS  2         // >= this many distinct locations (location-persistence)
#define SHADOW_COOLDOWN_MS    60000     // min gap between OBS_SHADOW emits for one device
#define AP_FP_REFRESH_MS      15000     // how often the AP-fingerprint snapshot is evaluated
#define AP_FP_CAP             8         // BSSIDs kept per fingerprint snapshot
#define PERSIST_TICK_MS       500       // task wakeup cadence when idle

static QueueHandle_t     s_sub;
static TaskHandle_t      s_task;
static persist_dev_t*    s_table;       // PERSIST_TABLE_CAP entries in PSRAM
static persist_locator_t s_locator;

// AP-fingerprint accumulation for the current refresh window.
static uint8_t  s_ap[AP_FP_CAP][6];
static uint8_t  s_ap_n;
static uint32_t s_last_ap_fp;
static uint8_t  s_cur_loc;              // current local (AP-fingerprint) location id

static uint32_t s_shadows;              // OBS_SHADOW emits (status/debug)

// ---- AP-fingerprint helpers -------------------------------------------------
static bool ap_known(const uint8_t* b) {
  for (uint8_t i = 0; i < s_ap_n; i++)
    if (memcmp(s_ap[i], b, 6) == 0) return true;
  return false;
}
static void ap_accumulate(const uint8_t* bssid) {
  if (s_ap_n < AP_FP_CAP && !ap_known(bssid)) memcpy(s_ap[s_ap_n++], bssid, 6);
}
static void ap_fp_refresh(void) {
  s_cur_loc = persist_locator_update(&s_locator, s_ap, s_ap_n);
  s_ap_n = 0;   // start a fresh snapshot for the next window
}

// BLE-device anomalies worth persistence-tracking: Flipper/skimmer/Flock have stable or fixed
// addresses, so tracking them across time+location is honest. Apple Find My (AirTag) is EXCLUDED —
// its address rotates every ~15 min, so it can't be correlated across sightings, and passive BLE
// can't tell the operator's own gear from a stalker's. Find My stays detection-only (see
// evt.h ANOM_BLE_AIRTAG): ble_scan still emits it and the app shows an ambient count, but it never
// enters the persistence table and never becomes an OBS_SHADOW.
static bool anom_is_ble_device(uint8_t subtype) {
  return subtype >= ANOM_BLE_FLIPPER && subtype <= ANOM_BLE_FLOCK;
}

static uint8_t score_of(uint8_t windows, uint8_t locations, uint8_t tier) {
  int s = windows * 40 + locations * 40 + (tier == TIER_TRACKER ? 40 : 0);
  return (uint8_t)(s > 255 ? 255 : s);
}

static void maybe_alert(persist_dev_t* d, uint32_t now) {
  if (d->tier == TIER_RANDOMIZED) return;                 // honesty guard: never headline a random ID
  uint8_t w = persist_window_count(d, now);
  uint8_t l = persist_location_count(d);
  if (w < SHADOW_MIN_WINDOWS || l < SHADOW_MIN_LOCATIONS) return;
  if (d->alerted_ms && now - d->alerted_ms < SHADOW_COOLDOWN_MS) return;
  d->alerted_ms = now;
  s_shadows++;

  bee_observation_t o = {};
  o.kind = OBS_SHADOW;
  memcpy(o.mac, d->mac, 6);
  o.rssi = d->peak_rssi;
  o.ts_ms = now;
  o.shadow.tier = d->tier;
  o.shadow.windows = w;
  o.shadow.locations = l;
  o.shadow.score = score_of(w, l, d->tier);
  o.shadow.first_ms = d->first_ms;
  evt_t e = {};
  e.topic = TOPIC_OBSERVATION;
  e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  ESP_LOGW(TAG, "SHADOW mac=%02x:%02x:%02x:%02x:%02x:%02x tier=%u win=%u loc=%u score=%u",
           d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5],
           d->tier, w, l, o.shadow.score);
}

static void on_observation(const evt_t* e) {
  const bee_observation_t* o = &e->u.obs;
  if (o->kind == OBS_SHADOW) return;                       // never re-process our own emissions
  if (swarm_roster_contains(o->mac)) return;               // never flag a swarm sibling
  uint32_t now = millis();

  // Location key: a peer's sighting (origin != 0) is a distinct vantage point (ids 8..15); a
  // local sighting uses the AP-fingerprint location id (0..7).
  uint8_t loc = (e->origin_id != 0) ? (uint8_t)(8 + (e->origin_id & 0x07))
                                    : (uint8_t)(s_cur_loc & 0x07);

  uint8_t tier;
  switch (o->kind) {
    case OBS_WIFI_AP:
      if (e->origin_id == 0) ap_accumulate(o->mac);        // only local APs define our location
      return;                                              // APs are infrastructure, not tracked
    case OBS_WIFI_STA:
      tier = persist_classify_wifi(o->mac);
      break;
    case OBS_BLE_DEV:
      tier = persist_classify_ble(o->mac, false);
      break;
    case OBS_ANOMALY:
      if (!anom_is_ble_device(o->anom.subtype)) return;    // only BLE-device anomalies are trackable
      tier = persist_classify_ble(o->mac, true);
      break;
    default:
      return;
  }
  persist_dev_t* d = persist_table_touch(o->mac, tier, loc, o->rssi, now);
  maybe_alert(d, now);
}

static void persist_task(void*) {
  for (;;) {
    evt_t e;
    if (xQueueReceive(s_sub, &e, pdMS_TO_TICKS(PERSIST_TICK_MS)) == pdTRUE) {
      on_observation(&e);
      while (xQueueReceive(s_sub, &e, 0) == pdTRUE) on_observation(&e);   // drain the rest
    }
    uint32_t now = millis();
    if (now - s_last_ap_fp >= AP_FP_REFRESH_MS) { ap_fp_refresh(); s_last_ap_fp = now; }
  }
}

// ---- module vtable ----------------------------------------------------------
static bool persist_init(void) {
  s_table = (persist_dev_t*)heap_caps_malloc(sizeof(persist_dev_t) * PERSIST_TABLE_CAP,
                                             MALLOC_CAP_SPIRAM);
  if (!s_table) { ESP_LOGE(TAG, "PSRAM alloc failed"); return false; }
  persist_table_init(s_table, PERSIST_TABLE_CAP);
  persist_locator_init(&s_locator);
  s_sub = bus_subscribe(TOPIC_OBSERVATION, 32);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  s_last_ap_fp = millis();
  return true;
}

static void persist_start(void) {
  xTaskCreatePinnedToCore(persist_task, "persist", 4096, NULL, 4, &s_task, 1);
  ESP_LOGI(TAG, "watching for shadows (cap %u)", PERSIST_TABLE_CAP);
}

static void persist_stop(void) {
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
}

static cJSON* persist_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "loc", s_cur_loc);
  cJSON_AddNumberToObject(j, "shadows", s_shadows);
  return j;
}

extern const bee_module_t mod_persist;
const bee_module_t mod_persist = {
  "persist",
  CAP_USES_PSRAM,
  persist_init, persist_start, persist_stop, nullptr, persist_status,
};
