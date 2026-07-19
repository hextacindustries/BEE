// mod/csi — passive WiFi motion tripwire (ARCHITECTURE §2.6, CLAUDE.md CSI).
// Channel State Information from received packets carries the multipath fingerprint of
// the room; a body moving through the RF path perturbs it. We watch the per-source CSI
// amplitude and fire OBS_CSI_EVENT when it deviates sharply from its own baseline.
//
// Radio: CSI is a passenger, never a driver. It fires for any packet received while some
// WiFi consumer holds a promiscuous window, so when armed it just enables esp_wifi CSI and
// RIDES wifi_enum's hopping windows — that's where packets (and their CSI) actually flow,
// across the channels where APs live. It also parks a *priority-1* home-channel promiscuous
// fallback lease so a lone BEE (no wifi_enum active) still self-sufficiently opens a window;
// priority 1 loses to any real consumer, so it never starves the scanner. (An earlier
// "dominant home-channel lock" at priority 11 starved wifi_enum onto the barren home channel
// and delivered rx=0 — do not reintroduce it.) The per-source temporal-delta metric tolerates
// the coarse hop cadence: a moving body still clears the trip ratio (validated on hardware).
// The CSI callback is a Core-0 copy-only tap (like core/rx); all math runs on Core 1. Delete
// this file + its registry line and motion sensing stops; nothing else references it.
#include <Arduino.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_wifi.h"
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "core/radio.h"

static const char* TAG = "csi";

// ---- tunables (empirical — tune against real motion on hardware) ------------
#define CSI_SNAP        64      // bytes of CSI copied per packet (32 I/Q subcarrier pairs)
#define CSI_RING_DEPTH  16
#define CSI_TRACKS      32      // per-source baselines (power of two)
#define CSI_WARMUP      8       // samples before a source can trip (settle the baseline)
#define CSI_THRESHOLD   1.2f    // ratio score motion/(mu+1): static asymptotes <1.0, so real
                                // motion clears 1.0 (validated on hardware); 1.2 leaves margin
#define CSI_EVENT_GAP_MS 800    // min spacing between events from one source

typedef struct {
  uint8_t mac[6];
  int8_t  rssi;
  uint8_t channel;
  uint8_t n;                    // CSI bytes copied (<= CSI_SNAP)
  int8_t  csi[CSI_SNAP];
} csi_sample_t;

typedef struct {
  bool     used;
  uint8_t  mac[6];
  uint16_t count;
  uint8_t  prevn;               // subcarriers stored in prev[]
  int16_t  prev[CSI_SNAP / 2];  // previous per-subcarrier amplitude vector
  float    mu;                  // EWMA baseline of the motion (change) metric
  uint32_t last_evt_ms;
} csi_track_t;

static QueueHandle_t s_ring;
static QueueHandle_t s_sub;
static TaskHandle_t  s_task;
static lease_id_t    s_lease = RADIO_LEASE_INVALID;
static volatile bool s_enabled;
static csi_track_t   s_tracks[CSI_TRACKS];

// counters (status())
static volatile uint32_t s_rx, s_dropped;
static uint32_t s_events;
static float    s_max_score;

static uint32_t machash(const uint8_t* m) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < 6; i++) { h ^= m[i]; h *= 16777619u; }
  return h;
}

// ---- Core-0 CSI callback (WiFi task context — copy only, 0-timeout enqueue) --
static void csi_cb(void* ctx, wifi_csi_info_t* info) {
  if (!info || !info->buf || info->len < 8) return;
  csi_sample_t s;
  memcpy(s.mac, info->mac, 6);
  s.rssi = info->rx_ctrl.rssi;
  s.channel = info->rx_ctrl.channel;
  uint16_t n = info->len; if (n > CSI_SNAP) n = CSI_SNAP;
  memcpy(s.csi, info->buf, n);
  s.n = (uint8_t)n;
  if (xQueueSend(s_ring, &s, 0) != pdTRUE) s_dropped++;
}

// ---- Core-1 processing ------------------------------------------------------
static csi_track_t* track_get(const uint8_t* mac) {
  csi_track_t* t = &s_tracks[machash(mac) & (CSI_TRACKS - 1)];
  if (!t->used || memcmp(t->mac, mac, 6) != 0) {  // free slot or collision → (re)claim
    memset(t, 0, sizeof(*t));
    t->used = true;
    memcpy(t->mac, mac, 6);
  }
  return t;
}

static void process(const csi_sample_t* s) {
  s_rx++;
  if (s->n < 8) return;
  // Per-subcarrier amplitude vector (L1 magnitude of each I/Q pair). Skip the first pair:
  // the hardware's first CSI word can be invalid and the DC subcarrier carries no multipath.
  int16_t amp[CSI_SNAP / 2]; int pairs = 0;
  for (int i = 2; i + 1 < s->n; i += 2)
    amp[pairs++] = (int16_t)(abs((int)s->csi[i]) + abs((int)s->csi[i + 1]));
  if (pairs == 0) return;

  csi_track_t* t = track_get(s->mac);
  if (t->prevn != pairs) {                   // first sample (or bandwidth changed) → seed
    memcpy(t->prev, amp, pairs * sizeof(int16_t));
    t->prevn = (uint8_t)pairs; t->count = 1;
    return;
  }
  // Motion signal = mean per-subcarrier change since the last packet from this source.
  // A static room → consecutive multipath fingerprints match → ~0; a moving body → large.
  uint32_t diff = 0;
  for (int i = 0; i < pairs; i++) diff += abs((int)amp[i] - (int)t->prev[i]);
  memcpy(t->prev, amp, pairs * sizeof(int16_t));
  float motion = (float)diff / pairs;

  if (t->count < 0xFFFF) t->count++;
  if (t->count == 2) { t->mu = motion + 1.0f; return; }   // seed the quiet baseline
  float score = motion / (t->mu + 1.0f);
  t->mu += 0.02f * (motion - t->mu);         // slow: keeps the quiet-change reference stable
  if (t->count < CSI_WARMUP) return;

  if (score > s_max_score) s_max_score = score;
  uint32_t now = millis();
  if (score >= CSI_THRESHOLD && now - t->last_evt_ms >= CSI_EVENT_GAP_MS) {
    t->last_evt_ms = now;
    int32_t q = (int32_t)(score * 100.0f); if (q > 32767) q = 32767;
    bee_observation_t o = {};
    o.kind = OBS_CSI_EVENT;
    memcpy(o.mac, s->mac, 6);
    o.rssi = s->rssi; o.channel = s->channel; o.ts_ms = now;
    o.csi.doppler_cq = (int16_t)q;
    evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
    bus_publish(TOPIC_OBSERVATION, &e);
    s_events++;
    ESP_LOGI(TAG, "motion %02X:%02X:%02X score=%.1f ch=%u",
             s->mac[3], s->mac[4], s->mac[5], score, s->channel);
  }
}

// Park a priority-1 home-channel promiscuous fallback: it only wins the WiFi window when no
// real consumer (wifi_enum et al.) wants one, so a lone BEE still opens a window for CSI
// without ever starving the scanner. Normally CSI just rides wifi_enum's higher-priority hops.
static void acquire_lock(void) {
  if (s_lease == RADIO_LEASE_INVALID)
    s_lease = radio_request(RADIO_WIFI_PROMISC, radio_home_channel(), 0, 1, nullptr, nullptr);
}
static void release_lock(void) {
  if (s_lease != RADIO_LEASE_INVALID) { radio_release(s_lease); s_lease = RADIO_LEASE_INVALID; }
}

static void set_enabled(bool en) {
  if (en == s_enabled) return;
  s_enabled = en;
  esp_wifi_set_csi(en);
  if (en) acquire_lock();
  else { release_lock(); memset(s_tracks, 0, sizeof(s_tracks)); }  // forget baselines while off
  ESP_LOGI(TAG, "%s", en ? "armed (rides wifi_enum; prio-1 fallback)" : "disarmed");
}

static void csi_task(void*) {
  for (;;) {
    csi_sample_t s;
    if (xQueueReceive(s_ring, &s, pdMS_TO_TICKS(100)) == pdTRUE && s_enabled) process(&s);
    evt_t e;
    while (xQueueReceive(s_sub, &e, 0) == pdTRUE)
      if (e.topic == TOPIC_CONFIG && e.u.config.key == CFG_CSI_ENABLED)
        set_enabled(e.u.config.value != 0);
  }
}

// ---- module vtable ----------------------------------------------------------
static bool csi_init(void) {
  s_ring = xQueueCreate(CSI_RING_DEPTH, sizeof(csi_sample_t));
  if (!s_ring) { ESP_LOGE(TAG, "ring alloc failed"); return false; }
  s_sub = bus_subscribe(TOPIC_CONFIG, 16);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }

  wifi_csi_config_t cfg = {};
  cfg.lltf_en = true; cfg.htltf_en = true; cfg.stbc_htltf2_en = true;
  cfg.ltf_merge_en = true; cfg.channel_filter_en = true; cfg.manu_scale = false; cfg.shift = 0;
  if (esp_wifi_set_csi_config(&cfg) != ESP_OK ||
      esp_wifi_set_csi_rx_cb(&csi_cb, NULL) != ESP_OK) {
    ESP_LOGE(TAG, "CSI cb/config rejected (CONFIG_ESP32_WIFI_CSI_ENABLED?)");
    return false;
  }
  s_enabled = config_get_bool(CFG_CSI_ENABLED, false);   // opt-in tripwire (default off)
  esp_err_t err = esp_wifi_set_csi(s_enabled);
  if (err != ESP_OK) { ESP_LOGE(TAG, "esp_wifi_set_csi: %s", esp_err_to_name(err)); return false; }

  xTaskCreatePinnedToCore(csi_task, "csi", 4096, NULL, 4, &s_task, 1);
  return true;
}

static void csi_start(void) {
  if (s_enabled) acquire_lock();               // arm the home-channel lock if enabled at boot
  ESP_LOGI(TAG, "%s (lease %d)", s_enabled ? "armed" : "disarmed", s_lease);
}

static void csi_stop(void) {
  release_lock();
  esp_wifi_set_csi(false);
}

static cJSON* csi_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j,   "on",   s_enabled);
  cJSON_AddNumberToObject(j, "rx",   s_rx);          // CSI packets processed
  cJSON_AddNumberToObject(j, "evt",  s_events);      // motion events fired
  cJSON_AddNumberToObject(j, "drop", s_dropped);     // ring overflow (near-ISR)
  cJSON_AddNumberToObject(j, "peak", (int)(s_max_score * 100));  // max score seen ×100
  return j;
}

extern const bee_module_t mod_csi;
const bee_module_t mod_csi = {
  "csi",
  CAP_RADIO_WIFI,
  csi_init, csi_start, csi_stop, nullptr, csi_status,
};
