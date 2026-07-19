#include "core/config.h"
#include "core/bus.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"

static const char* TAG = "config";
static const char* NS = "bee";

// NVS keys are <=15 chars; map the enum to short stable strings.
static const char* nvs_key(config_key_t k) {
  switch (k) {
    case CFG_HOME_CHANNEL:     return "home_ch";
    case CFG_POWER_MODE:       return "pwr_mode";
    case CFG_SCAN_INTENSITY:   return "scan_int";
    case CFG_DEAUTH_TEST_MODE: return "deauth_tm";
    case CFG_USB_MODE:         return "usb_mode";
    case CFG_MAX_RELAY_DEPTH:  return "relay_dep";
    case CFG_VPET_STATS:       return "vpet_st";
    case CFG_CSI_ENABLED:      return "csi_en";
    case CFG_PCAP_ENABLED:     return "pcap_en";
    case CFG_PCAP_CHANNEL:     return "pcap_ch";
    case CFG_NETSCAN_ENABLED:  return "netscan_en";
    case CFG_NETSCAN_OPEN_ONLY:return "netscan_oo";
    case CFG_BADUSB_ARMED:     return "badusb_arm";
    default:                   return "unknown";
  }
}

void config_init(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
}

uint32_t config_get_u32(config_key_t key, uint32_t dflt) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return dflt;
  uint32_t v = dflt;
  esp_err_t e = nvs_get_u32(h, nvs_key(key), &v);
  nvs_close(h);
  return (e == ESP_OK) ? v : dflt;
}

void config_set_u32(config_key_t key, uint32_t value) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
    ESP_LOGW(TAG, "nvs_open failed for %s", nvs_key(key));
    return;
  }
  if (nvs_set_u32(h, nvs_key(key), value) == ESP_OK) nvs_commit(h);
  nvs_close(h);
  evt_t e = { .topic = TOPIC_CONFIG, .origin_id = 0, .seq = 0 };
  e.u.config = (config_evt_t){ .key = (uint16_t)key, .value = (int32_t)value };
  bus_publish(TOPIC_CONFIG, &e);
}

bool config_get_bool(config_key_t key, bool dflt) {
  return config_get_u32(key, dflt ? 1 : 0) != 0;
}

void config_set_bool(config_key_t key, bool value) {
  config_set_u32(key, value ? 1 : 0);
}
