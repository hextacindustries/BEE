// core/rx.h — promiscuous RX pump (ARCHITECTURE §1.5 rx_pump / §3.1).
// The promiscuous RX callback runs near-ISR on Core 0: it does the ONE legal thing —
// copies a bounded frame snapshot into a ring and returns (the top firmware footgun
// is doing parse/alloc/log there). A single modal consumer (wifi_enum now; pcap later,
// never both — §1.2 one active WiFi consumer) drains the ring on Core 1 and parses.
//
// Ownership split: the Radio Manager stays the sole caller of promiscuous *enable*
// and channel (radio.cpp apply()). rx only installs the data-plane callback+filter,
// which are harmless while promiscuous is off (they simply never fire).
#pragma once
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// Bounded copy: enough for the 802.11 mgmt header (24 B) + fixed params (12 B) + the
// early tagged params (SSID is first). We don't need the whole frame for enumeration.
#define RX_SNAP_MAX 128
typedef struct {
  uint16_t len;                 // bytes copied (<= RX_SNAP_MAX)
  int8_t   rssi;
  uint8_t  channel;             // radio channel the frame was heard on
  uint8_t  buf[RX_SNAP_MAX];
} rx_frame_t;

void          rx_init(void);    // create ring, register promiscuous cb + mgmt filter (idempotent)
QueueHandle_t rx_ring(void);    // the single modal consumer drains rx_frame_t here
uint32_t      rx_dropped(void); // frames dropped because the ring was full

// Restore core/rx's own promiscuous cb + mgmt filter. A foreign exclusive consumer
// (mod/pcap) that swaps the single global promiscuous_rx_cb for its own wide capture
// calls this on disarm to hand the mgmt data-plane back to wifi_enum. No-op before rx_init.
void          rx_install_default(void);
