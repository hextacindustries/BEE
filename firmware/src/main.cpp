// PROJECT BEE — firmware entry.
// Boots the core runtime that must never crash (ARCHITECTURE §1): Event Bus, config,
// modal Radio Manager, module registry. With every feature module stripped, this
// still boots, holds the radio idle on the home channel, and heartbeats over serial.
// Feature modules (wifi_enum, ble_bridge, gossip, ...) land in the registry on top.
#include <Arduino.h>
#include "core/bus.h"
#include "core/config.h"
#include "core/netscan_target.h"
#include "core/radio.h"
#include "core/registry.h"
#include "core/storage.h"
#include "core/swarm_roster.h"

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\n\n\xF0\x9F\x90\x9D PROJECT BEE boot - free heap %u\n",
                (unsigned)ESP.getFreeHeap());

  bus_init();
  config_init();
  netscan_target_init();   // RAM-only STA target store (netscan picker); no NVS
  radio_init(config_home_channel());
  swarm_roster_init();     // seed our own MAC so sensing modules never report ourselves
  storage_init();          // mount + auto-prep the microSD (/pcaps, /scripts); degrades if absent
  registry_init_all();     // init() each feature; false = disabled cleanly
  radio_start();           // superframe task begins on Core 0
  registry_start_all();

  Serial.printf("\xF0\x9F\x90\x9D core up - %u module(s), heap %u\n",
                registry_count(), (unsigned)ESP.getFreeHeap());
}

void loop() {
  registry_tick_all(millis());

  static uint32_t last_hb;
  if (millis() - last_hb > 5000) {
    last_hb = millis();
    radio_mode_t m; uint8_t ch;
    radio_current(&m, &ch);
    Serial.printf("[hb] heap=%u bus_drops=%u radio_mode=%u ch=%u\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)bus_dropped(),
                  (unsigned)m, (unsigned)ch);
    registry_log_status();   // per-module counters (wifi_enum aps/pub, ...)
  }
  delay(50);
}
