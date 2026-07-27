#include "core/registry.h"
#include "esp_log.h"

static const char* TAG = "registry";

// ---- The module table -------------------------------------------------------
// Feature modules append here as they land (build order §10 step 2+), e.g.:
//   extern const bee_module_t mod_wifi_enum;
//   extern const bee_module_t mod_ble_bridge;
// and then list &mod_wifi_enum, &mod_ble_bridge below. Empty is valid: the core
// boots, holds the radio idle on the home channel, and does nothing else.
extern const bee_module_t mod_wifi_enum;   // mod/wifi_enum
extern const bee_module_t mod_csi;         // mod/csi
extern const bee_module_t mod_pcap;        // mod/pcap
extern const bee_module_t mod_netscan;     // mod/netscan
extern const bee_module_t mod_gossip;      // mod/gossip
extern const bee_module_t mod_vpet;        // mod/vpet
extern const bee_module_t mod_ble_bridge;  // mod/ble_bridge
extern const bee_module_t mod_ble_scan;    // mod/ble_scan
// CYT ROLLBACK (DEFCON): persistence/shadow engine de-registered for launch. Code stays in
// mod/persist/; re-enable by uncommenting this line and the s_modules[] entry below.
// See docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md
// extern const bee_module_t mod_persist;     // mod/persist

static const bee_module_t* const s_modules[] = {
  &mod_wifi_enum,    // producer: AP observations onto the bus
  &mod_csi,          // producer: CSI motion events onto the bus
  &mod_pcap,         // producer: promiscuous capture → microSD (exclusive WiFi consumer when armed)
  &mod_netscan,      // producer: CMD_NETSCAN_START → STA-connect + port scan (mesh suspends)
  &mod_gossip,       // producer+consumer: bus ↔ swarm (ESP-NOW)
  &mod_vpet,         // consumer: bus → mood/stats (personality + contagion)
  &mod_ble_bridge,   // consumer: bus → phone (Queen link) — starts the shared BLE GATT server
  &mod_ble_scan,     // producer: BLE discoveries — MUST start after ble_bridge (scan brings the
                     // NimBLE host up; starting it before the server registers aborts ble_gatts_start)
  // CYT ROLLBACK (DEFCON): re-enable with the extern above.
  // &mod_persist,      // consumer+producer: bus → persistence engine → OBS_SHADOW (shadow detection)
};
static const uint8_t s_count = sizeof(s_modules) / sizeof(s_modules[0]);

// active[] tracks which modules survived init() so start/tick skip disabled ones.
static bool s_active[sizeof(s_modules) / sizeof(void*) + 1];

const bee_module_t* const* registry_modules(void) { return s_modules; }
uint8_t registry_count(void) { return s_count; }

void registry_init_all(void) {
  for (uint8_t i = 0; i < s_count; i++) {
    const bee_module_t* m = s_modules[i];
    s_active[i] = m->init ? m->init() : true;
    ESP_LOGI(TAG, "%-12s %s", m->name, s_active[i] ? "init ok" : "disabled");
  }
}

void registry_start_all(void) {
  for (uint8_t i = 0; i < s_count; i++)
    if (s_active[i] && s_modules[i]->start) s_modules[i]->start();
}

void registry_tick_all(uint32_t now_ms) {
  for (uint8_t i = 0; i < s_count; i++)
    if (s_active[i] && s_modules[i]->tick) s_modules[i]->tick(now_ms);
}

void registry_log_status(void) {
  for (uint8_t i = 0; i < s_count; i++) {
    if (!s_active[i] || !s_modules[i]->status) continue;
    cJSON* j = s_modules[i]->status();
    if (!j) continue;
    char* s = cJSON_PrintUnformatted(j);
    if (s) { ESP_LOGI(TAG, "%-12s %s", s_modules[i]->name, s); cJSON_free(s); }
    cJSON_Delete(j);
  }
}
