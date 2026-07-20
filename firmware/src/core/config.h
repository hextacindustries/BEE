// core/config.h — persistent toggles/counters over NVS (ARCHITECTURE §1.4).
// Larger blobs (vpet state, identity keys, fingerprint cache) go to LittleFS later;
// this layer is NVS only. A set() publishes EVT_CONFIG so live modules react.
#pragma once
#include <stdint.h>
#include <stdbool.h>

// Known keys. The numeric id is what rides EVT_CONFIG; the NVS blob key is derived
// internally. Add keys here as modules need them.
typedef enum : uint16_t {
  CFG_HOME_CHANNEL = 1,   // mesh rendezvous channel (1/6/11)
  CFG_POWER_MODE,         // 0=ACTIVE 1=PATROL 2=DORMANT
  CFG_SCAN_INTENSITY,     // 0..3
  CFG_DEAUTH_TEST_MODE,   // hard ethics gate; false unless explicitly armed
  CFG_USB_MODE,           // 0=cdc 1=hid
  CFG_MAX_RELAY_DEPTH,    // gossip relay hop bound (§4.3, default 3)
  CFG_VPET_STATS,         // vpet stats packed forage|alert<<8|bond<<16|reson<<24 (byte order unchanged)
  CFG_CSI_ENABLED,        // csi motion tripwire on/off (toggleable, opt-in default off)
  CFG_PCAP_ENABLED,       // pcap USB capture arm/disarm (exclusive WiFi consumer, default off)
  CFG_PCAP_CHANNEL,       // channel pcap dwells on while armed (0 = home channel)
  CFG_NETSCAN_ENABLED,    // netscan STA-connect + port scan on/off (opt-in, default off)
  CFG_NETSCAN_OPEN_ONLY,  // 1 = only ever auto-connect to OPEN APs (default 1; safety rail)
  CFG_BADUSB_ARMED,       // hard arm gate for HID injection; false unless explicitly armed
  CFG_BEACON_MS,          // vpet presence/mood beacon cadence (Stealth Mode); 0 = Dark/silent
} config_key_t;

// CFG_BEACON_MS named presets (ms). Non-gated (benign): BLE-settable. 0 = Dark = the BEE
// originates no presence/mood beacon (still listens; local vpet + phone GATT unaffected).
enum {
  BEACON_MS_LIVELY  = 5000,
  BEACON_MS_NORMAL  = 15000,   // default (matches the old HEARTBEAT_MS)
  BEACON_MS_STEALTH = 60000,
  BEACON_MS_DARK    = 0,
};

void config_init(void);

uint32_t config_get_u32(config_key_t key, uint32_t dflt);
void     config_set_u32(config_key_t key, uint32_t value);
bool     config_get_bool(config_key_t key, bool dflt);
void     config_set_bool(config_key_t key, bool value);

static inline uint8_t config_home_channel(void) {
  return (uint8_t)config_get_u32(CFG_HOME_CHANNEL, BEE_HOME_CHANNEL_DEFAULT);
}
