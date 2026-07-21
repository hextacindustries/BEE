#include "core/espnow_io.h"
#include "core/radio.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_idf_version.h"
#include <string.h>

static const char* TAG = "espnow_io";

#define RX_RING_DEPTH 16
#define TX_RING_DEPTH 8
#define TX_PER_WINDOW 6          // frames flushed per mesh window (fits the ~200 ms slot)

static QueueHandle_t     s_rx, s_tx;
static volatile uint32_t s_rx_drop, s_tx_drop;
static lease_id_t        s_lease = RADIO_LEASE_INVALID;
static bool              s_inited;
static const uint8_t     BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// RX callback (WiFi task context, Core 0 — not a true HW ISR, so a 0-timeout send is
// legal). COPY ONLY into the ring; gossip parses/decrypts on Core 1. The recv-cb signature
// changed in IDF 5.0: the raw source MAC (arg 1) became esp_now_recv_info_t::src_addr.
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
static void recv_cb(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  const uint8_t* mac = info ? info->src_addr : nullptr;
#else
static void recv_cb(const uint8_t* mac, const uint8_t* data, int len) {
#endif
  if (len <= 0 || len > ESPNOW_FRAME_MAX) return;
  espnow_frame_t f;
  f.len = (uint8_t)len;
  if (mac) memcpy(f.src, mac, 6); else memset(f.src, 0, 6);   // sender's WiFi MAC (swarm_roster)
  memcpy(f.buf, data, len);
  if (xQueueSend(s_rx, &f, 0) != pdTRUE) s_rx_drop++;
}

// Fires on the radio task (Core 0) at the start of the mesh rendezvous window — the radio
// is pinned to the home channel for the next ~200 ms, so this is the one safe moment to
// broadcast. Drain a bounded batch; esp_now_send only queues to the WiFi driver (fast).
static void on_mesh(radio_mode_t, uint8_t, uint32_t, void*) {
  espnow_frame_t f;
  for (int i = 0; i < TX_PER_WINDOW; i++) {
    if (xQueueReceive(s_tx, &f, 0) != pdTRUE) break;
    esp_now_send(BCAST, f.buf, f.len);
  }
}

bool espnow_io_init(void) {
  if (s_inited) return true;
  s_rx = xQueueCreate(RX_RING_DEPTH, sizeof(espnow_frame_t));
  s_tx = xQueueCreate(TX_RING_DEPTH, sizeof(espnow_frame_t));
  if (!s_rx || !s_tx) { ESP_LOGE(TAG, "queue alloc failed"); return false; }
  if (esp_now_init() != ESP_OK) { ESP_LOGE(TAG, "esp_now_init failed"); return false; }
  esp_now_register_recv_cb(recv_cb);
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, BCAST, 6);
  p.channel = 0;                 // 0 = whatever channel we're on (home, in the mesh window)
  p.ifidx   = WIFI_IF_STA;
  p.encrypt = false;             // we seal payloads ourselves (AES-GCM), not ESP-NOW's LMK
  if (esp_now_add_peer(&p) != ESP_OK) { ESP_LOGE(TAG, "add broadcast peer failed"); return false; }
  s_inited = true;
  ESP_LOGI(TAG, "esp-now up (broadcast, rx=%d tx=%d)", RX_RING_DEPTH, TX_RING_DEPTH);
  return true;
}

void espnow_io_start(void) {
  if (s_lease == RADIO_LEASE_INVALID)
    s_lease = radio_request(RADIO_MESH, radio_home_channel(), 0, 10, on_mesh, NULL);
}

void espnow_io_stop(void) {
  if (s_lease != RADIO_LEASE_INVALID) { radio_release(s_lease); s_lease = RADIO_LEASE_INVALID; }
}

QueueHandle_t espnow_io_rx_ring(void) { return s_rx; }

bool espnow_io_enqueue_tx(const uint8_t* buf, uint8_t len) {
  if (!s_inited || len == 0 || len > ESPNOW_FRAME_MAX) return false;
  espnow_frame_t f;
  f.len = len;
  memcpy(f.buf, buf, len);
  if (xQueueSend(s_tx, &f, 0) != pdTRUE) { s_tx_drop++; return false; }
  return true;
}

uint32_t espnow_io_rx_dropped(void) { return s_rx_drop; }
uint32_t espnow_io_tx_dropped(void) { return s_tx_drop; }
