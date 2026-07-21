// mod/pcap — promiscuous capture → microSD (ARCHITECTURE §2.6, CLAUDE.md PCAP).
// Writes a truncated/filtered libpcap capture off the air to a real binary .pcap on the SD
// card. This is the deliberately-scoped MVP call (§8.5): snaplen-truncated, mgmt+data only,
// NOT wire-speed — a dense room will overflow the ring and we drop-with-counter rather than
// ever block RX.
//
// Radio: pcap is an EXCLUSIVE WiFi consumer. When armed it takes a high-priority
// (>wifi_enum) RADIO_WIFI_PROMISC lease dwelling on one channel and SWAPS the single global
// promiscuous_rx_cb (core/rx owns it normally, mgmt-only/128 B) for its own WIDE tap
// (mgmt+data, 256 B) feeding a private PSRAM ring; on disarm it calls rx_install_default()
// to hand the mgmt data-plane back to wifi_enum. Capturing ⇒ band-enum pauses (you chose a
// channel to watch). Core-0 copy-only cb (0-timeout enqueue); the drain runs on Core 1.
//
// Output: a fresh /pcaps/beeNNNN.pcap per capture (binary libpcap, opens in Wireshark as-is).
// No card ⇒ capture is a silent no-op sink (status "sd":false says so). The old USB-console
// base64 stream was retired 2026-07-21 once SD became the sink. Opt-in (CFG_PCAP_ENABLED,
// default off). Delete this file + its registry line and capture stops; nothing else refs it.
#include <Arduino.h>
#include <string.h>
#include <stdio.h>
#include <dirent.h>
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "core/radio.h"
#include "core/rx.h"
#include "core/storage.h"

static const char* TAG = "pcap";

// ---- tunables ---------------------------------------------------------------
#define PCAP_SNAP        256     // snaplen: truncate frames to this (header + early payload)
#define PCAP_RING_DEPTH  128     // PSRAM ring; ~34 KB. drop-with-counter on overflow
#define PCAP_DWELL_MS    3000    // long WiFi slice so capture dominates the superframe
#define PCAP_PRIO        12      // > wifi_enum (10): pcap is the exclusive consumer while armed
#define PCAP_LINKTYPE    105     // LINKTYPE_IEEE802_11 (raw 802.11, no radiotap)

typedef struct {
  uint32_t ts_sec, ts_usec;
  uint16_t incl_len;            // bytes copied (<= PCAP_SNAP)
  uint16_t orig_len;            // on-air length before truncation (sig_len)
  uint8_t  buf[PCAP_SNAP];
} pcap_rec_t;

static QueueHandle_t s_ring;
static StaticQueue_t s_ring_ctrl;       // queue control block (internal RAM, small)
static uint8_t*      s_ring_buf;        // queue storage (PSRAM)
static QueueHandle_t s_sub;             // CFG events
static TaskHandle_t  s_task;
static lease_id_t    s_lease = RADIO_LEASE_INVALID;
static volatile bool s_enabled;

// counters (status())
static volatile uint32_t s_dropped;     // ring overflow (near-ISR)
static uint32_t s_emitted;
static uint64_t s_bytes;

// SD sink: when a card is mounted we write a real binary .pcap into /pcaps (opens in Wireshark).
static FILE*    s_sd;                    // open capture file, or nullptr (no card / not capturing)
static char     s_sd_path[64];
static uint32_t s_sd_bytes;
static uint32_t s_sd_since_sync;         // records since last fflush (persist periodically)
static void sd_open(void);               // defined below arm/disarm; emit_record() calls sd_write()
static void sd_write(const uint8_t* rec, size_t len);
static void sd_close(void);

static uint8_t pcap_channel(void) {
  uint8_t c = (uint8_t)config_get_u32(CFG_PCAP_CHANNEL, 0);
  return c ? c : radio_home_channel();
}

// ---- Core-0 wide promiscuous callback (WiFi task context — copy only) --------
static void pcap_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  if (!p) return;
  uint16_t orig = p->rx_ctrl.sig_len;                 // includes FCS
  if (orig == 0) return;
  uint16_t n = orig > PCAP_SNAP ? PCAP_SNAP : orig;
  pcap_rec_t r;
  int64_t us = esp_timer_get_time();
  r.ts_sec  = (uint32_t)(us / 1000000);
  r.ts_usec = (uint32_t)(us % 1000000);
  r.incl_len = n; r.orig_len = orig;
  memcpy(r.buf, p->payload, n);
  if (xQueueSend(s_ring, &r, 0) != pdTRUE) s_dropped++;
}

// ---- Core-1 output: binary libpcap records → SD -----------------------------
static void emit_record(const pcap_rec_t* r) {
  uint8_t rec[16 + PCAP_SNAP];
  uint32_t incl = r->incl_len, orig = r->orig_len;
  memcpy(rec + 0,  &r->ts_sec,  4);
  memcpy(rec + 4,  &r->ts_usec, 4);
  memcpy(rec + 8,  &incl, 4);
  memcpy(rec + 12, &orig, 4);
  memcpy(rec + 16, r->buf, r->incl_len);
  sd_write(rec, 16 + r->incl_len);       // SD card (raw binary .pcap) — no-op if no card
  s_emitted++; s_bytes += r->incl_len;
}

// ---- SD .pcap sink ----------------------------------------------------------
// Pick the next free /pcaps/beeNNNN.pcap so captures never overwrite across reboots.
static void sd_pick_path(char* out, size_t cap) {
  uint32_t next = 0;
  DIR* d = opendir(STORAGE_PCAP_DIR);
  if (d) {
    struct dirent* e;
    while ((e = readdir(d)) != nullptr) {
      unsigned n;
      if (sscanf(e->d_name, "bee%u.pcap", &n) == 1 && n + 1 > next) next = n + 1;
    }
    closedir(d);
  }
  snprintf(out, cap, STORAGE_PCAP_DIR "/bee%04u.pcap", (unsigned)next);
}

// Open a fresh capture file and write the 24-byte libpcap global header (once, binary).
static void sd_open(void) {
  if (!storage_ready()) return;
  sd_pick_path(s_sd_path, sizeof(s_sd_path));
  s_sd = fopen(s_sd_path, "wb");
  if (!s_sd) { ESP_LOGW(TAG, "SD open %s failed", s_sd_path); return; }
  uint8_t h[24];
  const uint32_t magic = 0xa1b2c3d4;
  memcpy(h, &magic, 4);
  h[4] = 2; h[5] = 0; h[6] = 4; h[7] = 0;              // version 2.4
  memset(h + 8, 0, 8);                                  // thiszone + sigfigs
  uint32_t snap = PCAP_SNAP, net = PCAP_LINKTYPE;
  memcpy(h + 16, &snap, 4);
  memcpy(h + 20, &net, 4);
  fwrite(h, 1, sizeof(h), s_sd);
  s_sd_bytes = sizeof(h); s_sd_since_sync = 0;
  ESP_LOGI(TAG, "SD capture -> %s", s_sd_path);
}

// Append one binary libpcap record; fflush every 32 records so a yanked card loses little.
static void sd_write(const uint8_t* rec, size_t len) {
  if (!s_sd) return;
  fwrite(rec, 1, len, s_sd);
  s_sd_bytes += len;
  if (++s_sd_since_sync >= 32) { fflush(s_sd); s_sd_since_sync = 0; }
}

static void sd_close(void) {
  if (!s_sd) return;
  fflush(s_sd); fclose(s_sd); s_sd = nullptr;
  ESP_LOGI(TAG, "SD capture closed %s (%u B)", s_sd_path, (unsigned)s_sd_bytes);
}

// ---- arm / disarm -----------------------------------------------------------
static void arm(void) {
  // Swap the single global promiscuous data-plane to our wide tap. Harmless while the
  // radio has promiscuous off; fires once our lease puts the radio in PROMISC.
  wifi_promiscuous_filter_t f = {
    .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA
  };
  esp_wifi_set_promiscuous_filter(&f);
  esp_wifi_set_promiscuous_rx_cb(&pcap_cb);
  xQueueReset(s_ring);
  sd_open();                             // start a fresh /pcaps file if a card is present
  s_lease = radio_request(RADIO_WIFI_PROMISC, pcap_channel(), PCAP_DWELL_MS, PCAP_PRIO,
                          nullptr, nullptr);
  ESP_LOGI(TAG, "armed ch=%u (lease %d)", pcap_channel(), s_lease);
}

static void disarm(void) {
  if (s_lease != RADIO_LEASE_INVALID) { radio_release(s_lease); s_lease = RADIO_LEASE_INVALID; }
  rx_install_default();                                // hand mgmt data-plane back to wifi_enum
  sd_close();                                          // flush + close the /pcaps file
  ESP_LOGI(TAG, "disarmed");
}

static void set_enabled(bool en) {
  if (en == s_enabled) return;
  s_enabled = en;
  if (en) arm(); else disarm();
}

static void pcap_task(void*) {
  for (;;) {
    pcap_rec_t r;
    if (xQueueReceive(s_ring, &r, pdMS_TO_TICKS(100)) == pdTRUE && s_enabled) {
      emit_record(&r);
    }
    evt_t e;
    while (xQueueReceive(s_sub, &e, 0) == pdTRUE) {
      if (e.topic != TOPIC_CONFIG) continue;
      if (e.u.config.key == CFG_PCAP_ENABLED) set_enabled(e.u.config.value != 0);
      else if (e.u.config.key == CFG_PCAP_CHANNEL && s_enabled && s_lease != RADIO_LEASE_INVALID)
        radio_lease_set_channel(s_lease, pcap_channel());
    }
  }
}

// ---- module vtable ----------------------------------------------------------
static bool pcap_init(void) {
  s_ring_buf = (uint8_t*)heap_caps_malloc((size_t)PCAP_RING_DEPTH * sizeof(pcap_rec_t),
                                          MALLOC_CAP_SPIRAM);
  if (!s_ring_buf) { ESP_LOGE(TAG, "PSRAM ring alloc failed"); return false; }
  s_ring = xQueueCreateStatic(PCAP_RING_DEPTH, sizeof(pcap_rec_t), s_ring_buf, &s_ring_ctrl);
  s_sub = bus_subscribe(TOPIC_CONFIG, 16);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  rx_init();                                           // ensure the default data-plane exists to restore
  s_enabled = config_get_bool(CFG_PCAP_ENABLED, false);  // opt-in capture (default off)
  return true;
}

static void pcap_start(void) {
  xTaskCreatePinnedToCore(pcap_task, "pcap", 4096, NULL, 5, &s_task, 1);
  if (s_enabled) arm();                                // armed at boot (persisted flag)
  ESP_LOGI(TAG, "%s", s_enabled ? "armed" : "idle (opt-in)");
}

static void pcap_stop(void) {
  disarm();
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
}

static cJSON* pcap_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j,   "on",    s_enabled);
  cJSON_AddNumberToObject(j, "cap",   s_emitted);      // records captured off-air
  cJSON_AddNumberToObject(j, "kb",    (double)(s_bytes / 1024));
  cJSON_AddNumberToObject(j, "drop",  s_dropped);      // ring overflow
  cJSON_AddBoolToObject(j,   "sd",    s_sd != nullptr); // writing to a card right now
  if (s_sd) cJSON_AddNumberToObject(j, "sdkb", (double)(s_sd_bytes / 1024));
  return j;
}

extern const bee_module_t mod_pcap;
const bee_module_t mod_pcap = {
  "pcap",
  CAP_RADIO_WIFI | CAP_USES_PSRAM,
  pcap_init, pcap_start, pcap_stop, nullptr, pcap_status,
};
