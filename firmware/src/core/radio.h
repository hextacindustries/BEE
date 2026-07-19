// core/radio.h — the sole owner of the radio (ARCHITECTURE §0.A / §1.2).
// No other code calls esp_wifi_set_mode / esp_wifi_set_channel / promiscuous-enable
// / raw-TX. Modules REQUEST a mode+channel and act only inside their granted slice
// callback. MVP is modal, not concurrent: one WiFi consumer per superframe cycle,
// bracketed by mesh rendezvous windows pinned to the home channel so channel-hopping
// scans never silently kill the swarm (§8.2). The real-time scheduler is v1.1.
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef enum : uint8_t {
  RADIO_OFF = 0,
  RADIO_MESH,          // home channel, ESP-NOW TX/RX rendezvous window
  RADIO_WIFI_PROMISC,  // sniff: wifi_enum hop / pcap dwell / csi lock
  RADIO_WIFI_STA,      // netscan, connected
  RADIO_WIFI_RAWTX,    // deauth burst
} radio_mode_t;

typedef int16_t lease_id_t;              // -1 == invalid
#define RADIO_LEASE_INVALID ((lease_id_t)-1)

// Fired at the start of each slice the lease owns: "you have `mode` on `channel`
// for ~dwell_ms — go." Runs on the radio task (Core 0); keep it short and never
// block. Heavy work belongs on Core 1 behind the bus.
typedef void (*radio_slice_cb)(radio_mode_t mode, uint8_t channel, uint32_t dwell_ms, void* ctx);

void radio_init(uint8_t home_channel);   // brings WiFi up to a known idle state
void radio_start(void);                  // launches the superframe task (Core 0)

// Register intent. priority breaks ties when several WiFi consumers are waiting
// (higher wins); the loser simply gets no slice this cycle and waits — no error.
lease_id_t radio_request(radio_mode_t mode, uint8_t channel, uint32_t min_dwell_ms,
                         uint8_t priority, radio_slice_cb cb, void* ctx);
void radio_release(lease_id_t id);

// Retarget a live lease's channel between slices. Channel-hopping consumers
// (wifi_enum) advance this from their slice callback so the next cycle sniffs a new
// channel; the radio stays the sole caller of esp_wifi_set_channel. No-op on a bad id.
void radio_lease_set_channel(lease_id_t id, uint8_t channel);

void    radio_current(radio_mode_t* mode, uint8_t* channel);  // read-only (ESP-NOW TX)
uint8_t radio_home_channel(void);
