#include "core/rx.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include <string.h>

static const char* TAG = "rx";

// Depth sized to absorb a burst of beacons across one WiFi slice without blocking the
// (near-ISR) callback. 48 * ~132 B ~= 6 KB internal RAM — cheap, and drop-with-counter
// on overflow keeps the WiFi stack stable (never block RX).
#define RX_RING_DEPTH 48

static QueueHandle_t     s_ring;
static volatile uint32_t s_dropped;
static bool              s_inited;

// Runs in the WiFi task context on Core 0 (not a true HW ISR, so a 0-timeout
// xQueueSend is legal). COPY ONLY — no parse, no alloc, no log. Return fast.
static void promisc_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  rx_frame_t f;
  uint16_t n = p->rx_ctrl.sig_len;           // includes FCS; we cap it
  if (n > RX_SNAP_MAX) n = RX_SNAP_MAX;
  f.len = n;
  f.rssi = p->rx_ctrl.rssi;
  f.channel = p->rx_ctrl.channel;
  memcpy(f.buf, p->payload, n);
  if (xQueueSend(s_ring, &f, 0) != pdTRUE) s_dropped++;
}

void rx_install_default(void) {
  wifi_promiscuous_filter_t filt = { .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT };
  esp_wifi_set_promiscuous_filter(&filt);   // data-plane tap; radio owns promisc enable
  esp_wifi_set_promiscuous_rx_cb(&promisc_cb);
}

void rx_init(void) {
  if (s_inited) return;
  s_ring = xQueueCreate(RX_RING_DEPTH, sizeof(rx_frame_t));
  rx_install_default();
  s_inited = true;
  ESP_LOGI(TAG, "promiscuous pump ready (mgmt filter, ring=%d)", RX_RING_DEPTH);
}

QueueHandle_t rx_ring(void)  { return s_ring; }
uint32_t      rx_dropped(void) { return s_dropped; }
