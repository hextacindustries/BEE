#include "mod_idf/ble_host.h"
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_hs_id.h"
#include "host/ble_store.h"
#include "host/ble_sm.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "core/claim.h"

extern "C" void ble_store_config_init(void);   // provided by the NimBLE store/config component

static const char* TAG = "ble_host";

static bool     s_inited;
static bool     s_started;
static bool     s_synced;
static uint8_t  s_own_addr_type;

#define MAX_READY 4
static ble_ready_fn s_ready[MAX_READY];
static int          s_ready_n;

void ble_host_register_ready(ble_ready_fn fn) {
  if (s_ready_n < MAX_READY) s_ready[s_ready_n++] = fn;
}

bool ble_host_synced(void)            { return s_synced; }
uint8_t ble_host_own_addr_type(void)  { return s_own_addr_type; }

ble_uuid128_t bee_uuid128(uint32_t group0) {
  // NimBLE stores 128-bit UUIDs little-endian (value[0] = LSB = display byte 15). The base
  // ........-B33F-4BEE-8EE0-000000000000 in that LE order is the constant below; group0 fills
  // the leading display group (display bytes 0..3), which land at value[12..15] LSB-first.
  ble_uuid128_t u = {};
  u.u.type = BLE_UUID_TYPE_128;
  static const uint8_t base_le[16] = {
    0x00,0x00,0x00,0x00,0x00,0x00,   // trailing "000000000000"
    0xE0,0x8E,                        // "8EE0"
    0xEE,0x4B,                        // "4BEE"
    0x3F,0xB3,                        // "B33F"
    0x00,0x00,0x00,0x00               // group0 placeholder
  };
  memcpy(u.value, base_le, 16);
  u.value[12] = (uint8_t)(group0 & 0xFF);
  u.value[13] = (uint8_t)((group0 >> 8) & 0xFF);
  u.value[14] = (uint8_t)((group0 >> 16) & 0xFF);
  u.value[15] = (uint8_t)((group0 >> 24) & 0xFF);
  return u;
}

static void on_reset(int reason) {
  s_synced = false;
  ESP_LOGW(TAG, "controller reset; reason=%d", reason);
}

static void on_sync(void) {
  // Ensure we have an identity address, then resolve the best own-address type.
  ble_hs_util_ensure_addr(0);
  int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
  if (rc != 0) { ESP_LOGE(TAG, "infer_auto failed; rc=%d", rc); return; }
  s_synced = true;
  ESP_LOGI(TAG, "host synced (own_addr_type=%u)", s_own_addr_type);
  for (int i = 0; i < s_ready_n; i++) s_ready[i]();   // start advertising / scanning
}

static void host_task(void*) {
  nimble_port_run();                 // blocks until nimble_port_stop()
  nimble_port_freertos_deinit();
}

bool ble_host_ensure_init(void) {
  if (s_inited) return true;
  if (nimble_port_init() != ESP_OK) { ESP_LOGE(TAG, "nimble_port_init failed"); return false; }

  // Link security: LE Secure Connections + bonding, MITM passkey (DisplayOnly). The BEE
  // "displays" the passkey by injecting its persisted 6-digit claim code (the same code shown
  // in the UNCLAIMED adv name) on BLE_GAP_EVENT_PASSKEY_ACTION — so the phone's OS PIN dialog
  // must be answered with that code to bond. This is the connection-claim gate (design §Pairing
  // switch); the real barrier remains bond exclusivity (trust-on-first-use), the code is not a
  // strong secret. Distribute enc+id keys so bonds persist; WRITE_ENC chars trigger pairing.
  ble_hs_cfg.reset_cb        = on_reset;
  ble_hs_cfg.sync_cb         = on_sync;
  ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
  ble_hs_cfg.sm_io_cap       = BLE_HS_IO_DISPLAY_ONLY;
  ble_hs_cfg.sm_bonding      = 1;
  ble_hs_cfg.sm_mitm         = 1;
  ble_hs_cfg.sm_sc           = 1;
  ble_hs_cfg.sm_our_key_dist   = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

  ble_svc_gap_init();
  ble_svc_gatt_init();

  // Initial GAP name from claim state: "BEE-<code>" while UNCLAIMED (the code doubles as the
  // pairing passkey), or the operator name once CLAIMED. claim_init() ran in boot before this,
  // so the state is ready. ble_bridge's start_advertising() re-derives on every (re)advertise
  // so claim/name/release transitions update the advertised name live.
  char name[24];
  claim_gap_name(name, sizeof name);
  ble_svc_gap_device_name_set(name);

  ble_store_config_init();           // NVS-backed bond persistence (returning Queen skips re-pair)
  s_inited = true;
  ESP_LOGI(TAG, "nimble host initialised as %s", name);
  return true;
}

void ble_host_start(void) {
  if (s_started) return;
  s_started = true;
  nimble_port_freertos_init(host_task);
}
