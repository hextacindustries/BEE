// PROJECT BEE (pure-IDF fork) — firmware entry.
// The dual-stack build uses Arduino setup()/loop(); pure-IDF uses app_main(). Same
// boot sequence and 5 s heartbeat as ../firmware/src/main.cpp — the core runtime it
// drives (bus, config, radio, registry) is SHARED verbatim from that tree.
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "core/bus.h"
#include "core/claim.h"
#include "core/config.h"
#include "core/identity.h"
#include "core/msg_box.h"
#include "core/netscan_target.h"
#include "core/radio.h"
#include "core/registry.h"
#include "core/storage.h"
#include "core/swarm_roster.h"

static inline uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000ULL); }

extern "C" void app_main(void) {
  vTaskDelay(pdMS_TO_TICKS(300));
  printf("\n\n\xF0\x9F\x90\x9D PROJECT BEE (pure-IDF) boot - free heap %u\n",
         (unsigned)esp_get_free_heap_size());

  bus_init();
  config_init();
  identity_init();         // load-or-generate the X25519 messaging keypair (NVS); after config_init
  msg_box_init();          // directed-message hand-off rings (ble_bridge <-> gossip); MVP #8 M2
  netscan_target_init();   // RAM-only STA target store (netscan picker); no NVS
  radio_init(config_home_channel());
  swarm_roster_init();     // seed our own MAC so sensing modules never report ourselves
  storage_init();          // mount + auto-prep the microSD (/pcaps); degrades if absent
  claim_init();            // load-or-mint claim state (code/owner/name); honors SD /RELEASE. After storage, before BLE advertises.
  registry_init_all();     // init() each feature; false = disabled cleanly
  radio_start();           // superframe task begins on Core 0
  registry_start_all();

  printf("\xF0\x9F\x90\x9D core up - %u module(s), heap %u\n",
         registry_count(), (unsigned)esp_get_free_heap_size());

  uint32_t last_hb = 0;
  for (;;) {
    registry_tick_all(now_ms());

    uint32_t t = now_ms();
    if (t - last_hb > 5000) {
      last_hb = t;
      radio_mode_t m; uint8_t ch;
      radio_current(&m, &ch);
      printf("[hb] heap=%u bus_drops=%u radio_mode=%u ch=%u\n",
             (unsigned)esp_get_free_heap_size(), (unsigned)bus_dropped(),
             (unsigned)m, (unsigned)ch);
      registry_log_status();   // per-module counters (wifi_enum aps/pub, ...)
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}
