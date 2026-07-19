#include "core/radio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"

static const char* TAG = "radio";

// Superframe geometry (ARCHITECTURE §1.2). Coarse and modal by design.
#define MESH_WIN_MS        200   // home-channel rendezvous each cycle
#define WIFI_WIN_MS        600   // one active WiFi consumer per cycle
#define RADIO_TASK_CORE    0     // radio-time-critical work lives on PRO_CPU
#define RADIO_TASK_PRIO    18    // below the IDF WiFi task, above app logic
#define MAX_LEASES         8

typedef struct {
  bool           used;
  radio_mode_t   mode;
  uint8_t        channel;
  uint32_t       min_dwell_ms;
  uint8_t        priority;
  radio_slice_cb cb;
  void*          ctx;
} lease_t;

static lease_t s_leases[MAX_LEASES];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_home_ch = 6;
static volatile radio_mode_t s_cur_mode = RADIO_OFF;
static volatile uint8_t s_cur_ch = 6;
static TaskHandle_t s_task;
static bool s_wifi_up;

// esp_netif/event-loop may already exist under the Arduino layer; treat "already
// done" as success so we cooperate instead of aborting.
static void ok_or_exists(esp_err_t e, const char* what) {
  if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
    ESP_LOGE(TAG, "%s failed: %s", what, esp_err_to_name(e));
    abort();
  }
}

static void wifi_bring_up(void) {
  ok_or_exists(esp_netif_init(), "netif_init");
  ok_or_exists(esp_event_loop_create_default(), "event_loop");
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ok_or_exists(esp_wifi_init(&cfg), "wifi_init");
  ok_or_exists(esp_wifi_set_storage(WIFI_STORAGE_RAM), "wifi_storage");
  ok_or_exists(esp_wifi_set_mode(WIFI_MODE_STA), "wifi_mode");
  // Default STA netif + DHCP client, created BEFORE wifi_start so the driver binds it.
  // netscan reaches it via esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"); it sits idle
  // (no association) if netscan is absent. Tolerate one the Arduino layer already made.
  if (!esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")) esp_netif_create_default_wifi_sta();
  ok_or_exists(esp_wifi_start(), "wifi_start");
  s_wifi_up = true;
}

// The one place that touches mode/channel/promiscuous. Only re-applies on change.
static void apply(radio_mode_t mode, uint8_t ch) {
  if (mode == s_cur_mode && ch == s_cur_ch) return;
  // Promiscuous must be on for raw 802.11 injection too (esp_wifi_80211_tx), so RAWTX
  // shares the promiscuous data-plane with PROMISC — deauth transmits inside its slice.
  bool want_promisc = (mode == RADIO_WIFI_PROMISC || mode == RADIO_WIFI_RAWTX);
  bool have_promisc = (s_cur_mode == RADIO_WIFI_PROMISC || s_cur_mode == RADIO_WIFI_RAWTX);
  if (want_promisc != have_promisc)
    esp_wifi_set_promiscuous(want_promisc);
  // In connected STA mode the WiFi stack owns the channel — it locks to the AP on
  // association. Forcing esp_wifi_set_channel by hand there tears the link down, so only
  // the non-connected modes (mesh / promiscuous / raw-TX) set the channel manually.
  if (mode != RADIO_WIFI_STA && ch != s_cur_ch)
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  s_cur_mode = mode;
  s_cur_ch = ch;
}

// Copy the highest-priority in-use lease matching `want` (exact mode). Returns
// false if none. Copy under lock, fire the cb outside it.
static bool pick(radio_mode_t want, lease_t* out) {
  bool found = false;
  taskENTER_CRITICAL(&s_mux);
  int best = -1;
  for (int i = 0; i < MAX_LEASES; i++) {
    if (!s_leases[i].used || s_leases[i].mode != want) continue;
    if (best < 0 || s_leases[i].priority > s_leases[best].priority) best = i;
  }
  if (best >= 0) { *out = s_leases[best]; found = true; }
  taskEXIT_CRITICAL(&s_mux);
  return found;
}

// Highest-priority in-use WiFi consumer (any of PROMISC/STA/RAWTX).
static bool pick_wifi(lease_t* out) {
  bool found = false;
  taskENTER_CRITICAL(&s_mux);
  int best = -1;
  for (int i = 0; i < MAX_LEASES; i++) {
    if (!s_leases[i].used) continue;
    radio_mode_t m = s_leases[i].mode;
    if (m != RADIO_WIFI_PROMISC && m != RADIO_WIFI_STA && m != RADIO_WIFI_RAWTX) continue;
    if (best < 0 || s_leases[i].priority > s_leases[best].priority) best = i;
  }
  if (best >= 0) { *out = s_leases[best]; found = true; }
  taskEXIT_CRITICAL(&s_mux);
  return found;
}

static void superframe_task(void*) {
  for (;;) {
    lease_t l;
    // 0) A connected STA scan (netscan) owns the radio for its whole bounded run: it can't
    // leave the AP's channel for the home-channel mesh window without dropping the
    // association. So while an STA lease is held, the mesh rendezvous is SUSPENDED — the
    // node briefly leaves the swarm — and resumes the instant netscan releases. Connected
    // scans are opt-in and time-boxed, so this is a deliberate, temporary trade-off (§8.2).
    if (pick(RADIO_WIFI_STA, &l)) {
      apply(RADIO_WIFI_STA, l.channel);
      if (l.cb) l.cb(RADIO_WIFI_STA, l.channel, WIFI_WIN_MS, l.ctx);
      vTaskDelay(pdMS_TO_TICKS(WIFI_WIN_MS));
      continue;
    }

    // 1) Mesh rendezvous — always pin the home channel so the swarm stays coherent.
    apply(RADIO_MESH, s_home_ch);
    if (pick(RADIO_MESH, &l) && l.cb) l.cb(RADIO_MESH, s_home_ch, MESH_WIN_MS, l.ctx);
    vTaskDelay(pdMS_TO_TICKS(MESH_WIN_MS));

    // 2) One active WiFi consumer for this cycle (modal exclusivity).
    if (pick_wifi(&l)) {
      uint32_t dwell = l.min_dwell_ms > WIFI_WIN_MS ? l.min_dwell_ms : WIFI_WIN_MS;
      apply(l.mode, l.channel);
      if (l.cb) l.cb(l.mode, l.channel, dwell, l.ctx);
      vTaskDelay(pdMS_TO_TICKS(dwell));
    } else {
      // Nobody wants WiFi: idle on the home channel (still a good mesh member).
      apply(RADIO_MESH, s_home_ch);
      vTaskDelay(pdMS_TO_TICKS(WIFI_WIN_MS));
    }
  }
}

void radio_init(uint8_t home_channel) {
  s_home_ch = home_channel ? home_channel : 6;
  s_cur_ch = s_home_ch;
  for (int i = 0; i < MAX_LEASES; i++) s_leases[i].used = false;
  wifi_bring_up();
  apply(RADIO_MESH, s_home_ch);
  ESP_LOGI(TAG, "up, home channel %u", s_home_ch);
}

void radio_start(void) {
  if (s_task) return;
  xTaskCreatePinnedToCore(superframe_task, "radio_mgr", 4096, NULL,
                          RADIO_TASK_PRIO, &s_task, RADIO_TASK_CORE);
}

lease_id_t radio_request(radio_mode_t mode, uint8_t channel, uint32_t min_dwell_ms,
                         uint8_t priority, radio_slice_cb cb, void* ctx) {
  lease_id_t id = RADIO_LEASE_INVALID;
  taskENTER_CRITICAL(&s_mux);
  for (int i = 0; i < MAX_LEASES; i++) {
    if (!s_leases[i].used) {
      s_leases[i] = (lease_t){ true, mode, channel, min_dwell_ms, priority, cb, ctx };
      id = i;
      break;
    }
  }
  taskEXIT_CRITICAL(&s_mux);
  if (id == RADIO_LEASE_INVALID) ESP_LOGW(TAG, "lease table full");
  return id;
}

void radio_release(lease_id_t id) {
  if (id < 0 || id >= MAX_LEASES) return;
  taskENTER_CRITICAL(&s_mux);
  s_leases[id].used = false;
  taskEXIT_CRITICAL(&s_mux);
}

void radio_lease_set_channel(lease_id_t id, uint8_t channel) {
  if (id < 0 || id >= MAX_LEASES) return;
  taskENTER_CRITICAL(&s_mux);
  if (s_leases[id].used) s_leases[id].channel = channel;
  taskEXIT_CRITICAL(&s_mux);
}

void radio_current(radio_mode_t* mode, uint8_t* channel) {
  if (mode) *mode = s_cur_mode;
  if (channel) *channel = s_cur_ch;
}

uint8_t radio_home_channel(void) { return s_home_ch; }
