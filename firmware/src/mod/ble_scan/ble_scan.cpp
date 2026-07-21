// mod/ble_scan — BLE device discovery / advertisement sniffing (ARCHITECTURE §2.5).
// Passive observer: it never connects, just listens to advertisements and publishes one
// EVT_OBSERVATION{OBS_BLE_DEV} per novel-or-refreshed device (mac, rssi, appearance). The
// bus carries those to ble_bridge (→ phone, TLV_BLE) and gossip (→ swarm) with no extra
// wiring. BLE runs through the ESP32-S3 coexistence layer, NOT a radio slice, so this holds
// no radio lease and coexists with WiFi sniffing + ble_bridge's GATT peripheral: all three
// share ONE BLE controller (NimBLE time-slices scan/advertise/connection). Remove this file
// + its registry line and BLE discovery stops; nothing else references it.
#include <NimBLEDevice.h>
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/swarm_roster.h"

static const char* TAG = "ble_scan";

// ---- tunables ---------------------------------------------------------------
#define BLE_SCAN_INTERVAL 160     // 0.625 ms units = 100 ms between scan windows
#define BLE_SCAN_WINDOW   96      // 0.625 ms units = 60 ms listen per interval (~60% duty)
#define DEV_CAP           512     // dedup table size (power of two); ~10 KB PSRAM
#define DEV_REFRESH_MS    30000   // re-publish a still-present device at most this often
// Hold publishing for the first few seconds after scan start so a fresh unit's very first
// boot (empty swarm_roster in NVS) doesn't mis-report a sibling before gossip learns it.
// After a reboot the roster reloads from NVS and is already warm — this only matters the
// first time a newly-flashed unit powers on. BLE devices re-advertise constantly, so a brief
// hold loses nothing permanently.
#define BLE_OBS_GRACE_MS  3000
static uint32_t s_scan_start_ms;

typedef struct {
  bool     used;
  uint8_t  mac[6];
  uint32_t last_ms;
} dev_ent_t;
static dev_ent_t* s_tab;

// counters (status())
static uint32_t s_seen, s_pub;

static uint32_t machash(const uint8_t* m) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < 6; i++) { h ^= m[i]; h *= 16777619u; }
  return h;
}

// Publish on a novel device or after the refresh interval (touched only by the scan
// callback — single NimBLE host-task consumer, so no lock). Stale entries (not seen for
// DEV_REFRESH_MS) are reclaimable: without this the open-addressed table saturates in
// seconds at a con (BLE privacy MACs rotate constantly) and discovery goes silently dead.
// Reclaiming overwrites a used slot in place (never blanks it), so probe chains stay intact.
static bool table_upsert(const uint8_t* mac, uint32_t now) {
  uint32_t start = machash(mac) & (DEV_CAP - 1);
  int32_t  reclaim = -1;                               // first empty-or-stale slot on the chain
  for (uint32_t i = 0; i < DEV_CAP; i++) {
    uint32_t idx = (start + i) & (DEV_CAP - 1);
    dev_ent_t* e = &s_tab[idx];
    if (!e->used) { if (reclaim < 0) reclaim = idx; break; }   // empty terminates the probe
    if (memcmp(e->mac, mac, 6) == 0) {
      if (now - e->last_ms < DEV_REFRESH_MS) return false;
      e->last_ms = now; return true;                  // refresh
    }
    if (reclaim < 0 && now - e->last_ms >= DEV_REFRESH_MS) reclaim = idx;  // agable slot
  }
  if (reclaim < 0) return false;                       // table full of fresh entries → drop
  dev_ent_t* e = &s_tab[reclaim];
  e->used = true; memcpy(e->mac, mac, 6); e->last_ms = now;
  return true;                                          // novel (or recycled a stale slot)
}

// ---- Rogue/tracker BLE sniffers (Marauder-style, ARCHITECTURE §2.5). Classify each
// advertisement and flag notable devices as OBS_ANOMALY (new ANOM_BLE_* subtypes) — the same
// path the WiFi sniffers use, so these land in the phone's Alerts dashboard and drive vpet
// Alertness with no extra wiring. All passive: we only read advertisements, never connect or
// spam. Signatures (company IDs are little-endian in the manufacturer-data blob):
//   * AirTag / Find My — Apple mfg 0x004C with offline-finding type 0x12 (AirTag-class tracker).
//   * Flipper Zero     — Flipper Devices mfg 0x0FBA, or service UUID 0x3081/0x3082/0x3083.
//   * Card skimmer     — advertised name HC-03 / HC-05 / HC-06 (cheap BT-serial skimmer modules).
//   * Flock camera     — XUNTONG mfg OUI 0x09C8 + a "TN"-prefixed serial (Flock Safety ALPR).
#define BLE_ANOM_SEEN_CAP   32
#define BLE_ANOM_REFRESH_MS 60000        // re-alert the same (mac,subtype) at most once a minute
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
  uint32_t now = millis();
  if (!ble_anom_should(mac, subtype, now)) return;
  s_ble_anoms++;
  bee_observation_t o = {};
  o.kind = OBS_ANOMALY;
  memcpy(o.mac, mac, 6);
  o.rssi = rssi; o.channel = 0; o.ts_ms = now;
  o.flags = 0;
  o.anom.subtype = subtype; o.anom.sources = 0;
  evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  ESP_LOGW(TAG, "BLE SNIFF %s mac=%02x:%02x:%02x:%02x:%02x:%02x rssi=%d",
           subtype == ANOM_BLE_AIRTAG  ? "findmy/airtag" :
           subtype == ANOM_BLE_FLIPPER ? "flipper"       :
           subtype == ANOM_BLE_SKIMMER ? "skimmer" : "flock",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], rssi);
}

// Inspect one advertisement for the sniffer signatures (own dedup — runs before the generic
// novelty gate so a saturated device table never hides a tracker).
static void classify_ble(NimBLEAdvertisedDevice* d, const uint8_t* mac) {
  const int8_t rssi = (int8_t)d->getRSSI();
  if (d->haveManufacturerData()) {
    std::string md = d->getManufacturerData();
    const uint8_t* m = (const uint8_t*)md.data();
    const size_t n = md.size();
    if (n >= 2) {
      const uint16_t cid = (uint16_t)m[0] | ((uint16_t)m[1] << 8);   // company ID (LE)
      if (cid == 0x004C) {                                           // Apple
        if (n >= 3 && m[2] == 0x12) ble_anom_emit(ANOM_BLE_AIRTAG, mac, rssi);  // Find My
      } else if (cid == 0x0FBA) {                                    // Flipper Devices Inc.
        ble_anom_emit(ANOM_BLE_FLIPPER, mac, rssi);
      } else if (cid == 0x09C8) {                                    // XUNTONG (Flock Safety)
        bool tn = false;
        for (size_t i = 2; i + 1 < n; i++) if (m[i] == 'T' && m[i + 1] == 'N') { tn = true; break; }
        if (tn) ble_anom_emit(ANOM_BLE_FLOCK, mac, rssi);
      }
    }
  }
  if (d->isAdvertisingService(NimBLEUUID((uint16_t)0x3081)) ||       // Flipper variants
      d->isAdvertisingService(NimBLEUUID((uint16_t)0x3082)) ||
      d->isAdvertisingService(NimBLEUUID((uint16_t)0x3083)))
    ble_anom_emit(ANOM_BLE_FLIPPER, mac, rssi);
  if (d->haveName()) {
    std::string nm = d->getName();
    if (nm == "HC-03" || nm == "HC-05" || nm == "HC-06")
      ble_anom_emit(ANOM_BLE_SKIMMER, mac, rssi);
  }
}

class ScanCb : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice* d) override {
    s_seen++;
    // NimBLEAddress::getNative() is little-endian (LSB first); reverse to human MSB-first
    // so it matches the on-air MAC ordering wifi_enum uses. Bind the address to a named
    // local FIRST: getAddress() returns a temporary, and getNative() points into it — reading
    // through the pointer after the temporary dies (end of statement) is a use-after-free.
    NimBLEAddress addr = d->getAddress();
    const uint8_t* raw = addr.getNative();
    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = raw[5 - i];
    if (millis() - s_scan_start_ms < BLE_OBS_GRACE_MS) return;  // let the roster warm on first boot
    if (swarm_roster_contains(mac)) return;            // our own swarm — never observe/warn on siblings
    classify_ble(d, mac);                              // tracker/rogue sniffers (own dedup)
    if (!table_upsert(mac, millis())) return;

    bee_observation_t o = {};
    o.kind = OBS_BLE_DEV;
    memcpy(o.mac, mac, 6);
    o.rssi = (int8_t)d->getRSSI();
    o.channel = 0;                                     // adv hops 37/38/39; not exposed here
    o.ts_ms = millis();
    o.ble.appearance = d->haveAppearance() ? d->getAppearance() : 0;
    evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
    bus_publish(TOPIC_OBSERVATION, &e);
    s_pub++;
  }
};

// ---- module vtable ----------------------------------------------------------
static bool ble_scan_init(void) {
  s_tab = (dev_ent_t*)heap_caps_calloc(DEV_CAP, sizeof(dev_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_tab) { ESP_LOGE(TAG, "PSRAM table alloc failed"); return false; }
  if (!NimBLEDevice::getInitialized()) NimBLEDevice::init("BEE");  // shared controller (also ble_bridge)
  return true;
}

static void ble_scan_start(void) {
  s_scan_start_ms = millis();                               // start the publish grace window
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new ScanCb(), true);   // want duplicates → track presence
  scan->setActiveScan(false);                               // passive observer (no scan requests)
  scan->setInterval(BLE_SCAN_INTERVAL);
  scan->setWindow(BLE_SCAN_WINDOW);
  scan->setMaxResults(0);                                   // callback-only; don't buffer results
  scan->start(0, nullptr, false);                           // 0 = scan forever
  ESP_LOGI(TAG, "passive scan running");
}

static void ble_scan_stop(void) {
  NimBLEDevice::getScan()->stop();
}

static cJSON* ble_scan_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "seen", s_seen);   // advertisements observed
  cJSON_AddNumberToObject(j, "pub",  s_pub);    // devices published (deduped)
  cJSON_AddNumberToObject(j, "sniffs", s_ble_anoms);  // tracker/rogue detections emitted
  return j;
}

extern const bee_module_t mod_ble_scan;
const bee_module_t mod_ble_scan = {
  "ble_scan",
  CAP_RADIO_BLE | CAP_USES_PSRAM,
  ble_scan_init, ble_scan_start, ble_scan_stop, nullptr, ble_scan_status,
};
