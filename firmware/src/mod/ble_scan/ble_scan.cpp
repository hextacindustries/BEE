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

static const char* TAG = "ble_scan";

// ---- tunables ---------------------------------------------------------------
#define BLE_SCAN_INTERVAL 160     // 0.625 ms units = 100 ms between scan windows
#define BLE_SCAN_WINDOW   96      // 0.625 ms units = 60 ms listen per interval (~60% duty)
#define DEV_CAP           512     // dedup table size (power of two); ~10 KB PSRAM
#define DEV_REFRESH_MS    30000   // re-publish a still-present device at most this often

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
  return j;
}

extern const bee_module_t mod_ble_scan;
const bee_module_t mod_ble_scan = {
  "ble_scan",
  CAP_RADIO_BLE | CAP_USES_PSRAM,
  ble_scan_init, ble_scan_start, ble_scan_stop, nullptr, ble_scan_status,
};
