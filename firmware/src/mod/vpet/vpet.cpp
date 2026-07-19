// mod/vpet — the "bee waifu" (ARCHITECTURE §2.12, CLAUDE.md VPet System).
// A pure Event-Bus citizen: it touches no radio and no shared codec. It CONSUMES the
// bus and grows 4 stats from what the swarm senses, derives a mood, and PUBLISHES its
// state (EVT_VPET, origin 0). gossip carries that to peers as a MOOD record and
// republishes peers' moods back as EVT_VPET(origin!=0), which infects this BEE's mood.
// ble_bridge notifies the phone. No permadeath: neglect → stasis (amber), broken by any
// activity. The 4 stats persist across reboots in NVS (one packed u32 — the right store
// for a few bytes; LittleFS is reserved for the real blobs). Delete this file + its
// registry line and the swarm loses a personality — nothing else references it.
//
// Stat sources (CLAUDE.md): Alertness←discovery rate, Threat Sense←anomalies,
// Courage←interaction/aggression, Resonance←swarm proximity + mood contagion.
#include <Arduino.h>
#include <string.h>
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"

static const char* TAG = "vpet";

// ---- tunables ---------------------------------------------------------------
#define STAT_MAX        100
#define STAT_FLOOR      5            // stats drift down to here, never to zero (no guilt)
#define TICK_MS         250
#define DECAY_MS        3000         // arousal cools / stats drift on this cadence
#define HEARTBEAT_MS    15000        // republish state even if unchanged (keeps mesh + phone live)
#define PERSIST_MS      60000        // flush stats to LittleFS at most this often
#define STASIS_IDLE_MS  120000       // no activity this long → encased in amber

static QueueHandle_t s_sub;
static TaskHandle_t  s_task;

// live state
static uint8_t  s_alert = 10, s_threat = 10, s_courage = 10, s_reson = 10;
static uint8_t  s_arousal;            // transient excitement 0..100; decays fast
static uint8_t  s_mood = MOOD_CALM;
static bool     s_stasis;
static uint32_t s_last_activity;
static bool     s_dirty;              // stats changed since last persist
static uint32_t s_last_decay, s_last_persist, s_last_pub;
static vpet_evt_t s_pub_last;         // last published snapshot (change detection)

// counters (status())
static uint32_t s_pub_count, s_infect_count, s_peer_seen;

// ---- helpers ----------------------------------------------------------------
static void bump(uint8_t* s, int d) {          // clamp to [FLOOR..MAX], flag persist
  int x = (int)*s + d;
  if (x > STAT_MAX) x = STAT_MAX;
  if (x < STAT_FLOOR) x = STAT_FLOOR;
  if ((uint8_t)x != *s) { *s = (uint8_t)x; s_dirty = true; }
}
static void arouse(int d) {
  int x = (int)s_arousal + d;
  s_arousal = (uint8_t)(x > 100 ? 100 : (x < 0 ? 0 : x));
}
static void mark_active(uint32_t now) { s_last_activity = now; if (s_stasis) s_stasis = false; }

static uint8_t mood_to_arousal(uint8_t m) {
  switch (m) {
    case MOOD_FIERCE:   return 90;
    case MOOD_AGITATED: return 75;
    case MOOD_ALERT:    return 45;
    case MOOD_CURIOUS:  return 20;
    case MOOD_DORMANT:  return 0;
    default:            return 5;   // CALM
  }
}

static uint8_t compute_mood(void) {
  if (s_stasis) return MOOD_DORMANT;
  if (s_arousal >= 60) return (s_threat >= s_courage) ? MOOD_AGITATED : MOOD_FIERCE;
  if (s_arousal >= 30) return MOOD_ALERT;
  if (s_arousal >= 12) return MOOD_CURIOUS;
  return MOOD_CALM;
}

static void snapshot(vpet_evt_t* v) {
  v->mood = compute_mood();
  v->alertness = s_alert; v->threat = s_threat;
  v->courage = s_courage; v->resonance = s_reson;
  v->stasis = s_stasis ? 1 : 0;
}

static void publish_state(uint32_t now) {
  vpet_evt_t v; snapshot(&v);
  s_mood = v.mood;
  evt_t e = {};
  e.topic = TOPIC_VPET; e.origin_id = 0; e.u.vpet = v;
  bus_publish(TOPIC_VPET, &e);
  s_pub_last = v; s_pub_count++; s_last_pub = now;
}

// ---- persistence: 4 stats packed into one NVS u32 ---------------------------
static void persist_load(void) {
  uint32_t p = config_get_u32(CFG_VPET_STATS, 0);
  if (p == 0) return;                          // unset (stats always >= FLOOR) → defaults
  s_alert   = p & 0xFF;      s_threat = (p >> 8)  & 0xFF;
  s_courage = (p >> 16) & 0xFF; s_reson = (p >> 24) & 0xFF;
  ESP_LOGI(TAG, "loaded stats A%u T%u C%u R%u", s_alert, s_threat, s_courage, s_reson);
}
static void persist_save(void) {
  uint32_t p = s_alert | ((uint32_t)s_threat << 8) |
               ((uint32_t)s_courage << 16) | ((uint32_t)s_reson << 24);
  config_set_u32(CFG_VPET_STATS, p);
  s_dirty = false;
}

// ---- event handling ---------------------------------------------------------
static void on_observation(const evt_t* e) {
  const bee_observation_t* o = &e->u.obs;
  bool anomaly = (o->kind == OBS_ANOMALY) || (o->flags & OBSF_ROGUE_SUSPECT);
  if (e->origin_id != 0) {
    // A peer's sensing reached us → proof of swarm proximity.
    bump(&s_reson, +1); arouse(+2);
    s_peer_seen++;
  } else if (anomaly) {
    bump(&s_threat, +5); bump(&s_courage, +1); arouse(+20);
  } else if (o->kind == OBS_CSI_EVENT) {
    bump(&s_threat, +3); arouse(+15);            // something moved nearby — senses sharpen
  } else {
    bump(&s_alert, +2); arouse(+8);              // a discovery
  }
}

static void on_peer_mood(const vpet_evt_t* v) {
  // Mood contagion: a more-excited neighbour pulls our arousal up (infection only
  // excites — a calm peer never drags an alert BEE down). Presence lifts Resonance.
  s_infect_count++;
  bump(&s_reson, +2);
  uint8_t pa = v->stasis ? 0 : mood_to_arousal(v->mood);
  if (pa > s_arousal) arouse((pa - s_arousal) / 4 + 1);
  if (v->threat > s_threat + 20) bump(&s_threat, +2);   // neighbour smells a threat
}

static void handle_event(const evt_t* e) {
  uint32_t now = millis();
  if (e->topic & TOPIC_OBSERVATION) { on_observation(e); mark_active(now); }
  else if (e->topic & TOPIC_VPET) {
    if (e->origin_id == 0) return;               // our own echo — ignore
    on_peer_mood(&e->u.vpet); mark_active(now);
  } else if (e->topic & TOPIC_COMMAND) {
    if (e->u.command.op == CMD_VPET_INTERACT) {  // petting
      bump(&s_courage, +3); bump(&s_reson, +1); arouse(+15); mark_active(now);
    }
  }
}

static void decay(void) {
  arouse(-5);
  // gentle drift toward the floor so an idle-but-awake BEE mellows without ever dying.
  bump(&s_alert, -1); bump(&s_threat, -1); bump(&s_courage, -1); bump(&s_reson, -1);
}

static void vpet_task(void*) {
  for (;;) {
    evt_t e;
    if (xQueueReceive(s_sub, &e, pdMS_TO_TICKS(TICK_MS)) == pdTRUE) {
      handle_event(&e);
      while (xQueueReceive(s_sub, &e, 0) == pdTRUE) handle_event(&e);   // drain the rest
    }
    uint32_t now = millis();

    if (!s_stasis && now - s_last_activity > STASIS_IDLE_MS) s_stasis = true;  // → amber
    if (!s_stasis && now - s_last_decay >= DECAY_MS) { decay(); s_last_decay = now; }

    vpet_evt_t cur; snapshot(&cur);
    if (memcmp(&cur, &s_pub_last, sizeof(cur)) != 0 || now - s_last_pub >= HEARTBEAT_MS)
      publish_state(now);

    if (s_dirty && now - s_last_persist >= PERSIST_MS) { persist_save(); s_last_persist = now; }
  }
}

// ---- module vtable ----------------------------------------------------------
static bool vpet_init(void) {
  s_sub = bus_subscribe(TOPIC_OBSERVATION | TOPIC_VPET | TOPIC_COMMAND, 64);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  persist_load();
  s_last_activity = millis();
  return true;
}

static void vpet_start(void) {
  xTaskCreatePinnedToCore(vpet_task, "vpet", 4096, NULL, 4, &s_task, 1);
  ESP_LOGI(TAG, "hatched A%u T%u C%u R%u", s_alert, s_threat, s_courage, s_reson);
}

static void vpet_stop(void) {
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
  if (s_dirty) persist_save();
}

static cJSON* vpet_status(void) {
  static const char* names[] = {"dormant","calm","curious","alert","agitated","fierce"};
  cJSON* j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "mood", names[s_mood <= MOOD_FIERCE ? s_mood : 1]);
  cJSON_AddNumberToObject(j, "alert",  s_alert);
  cJSON_AddNumberToObject(j, "threat", s_threat);
  cJSON_AddNumberToObject(j, "courage",s_courage);
  cJSON_AddNumberToObject(j, "reson",  s_reson);
  cJSON_AddNumberToObject(j, "arous",  s_arousal);
  cJSON_AddBoolToObject(j,   "amber",  s_stasis);
  cJSON_AddNumberToObject(j, "infect", s_infect_count);   // peer moods that reached us
  cJSON_AddNumberToObject(j, "peers",  s_peer_seen);      // peer observations seen
  return j;
}

extern const bee_module_t mod_vpet;
const bee_module_t mod_vpet = {
  "vpet",
  0,                                   // no radio, no PSRAM — a pure bus citizen
  vpet_init, vpet_start, vpet_stop, nullptr, vpet_status,
};
