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
// The 4 stats each map 1:1 to a real driver, so the phone can show them honestly:
//   FORAGE    ← ordinary discoveries (novel AP/STA/BLE/port) — the "finding nectar" stat
//   ALERTNESS ← danger: anomalies, rogue-AP suspects, CSI motion (a peer's alarm nudges it)
//   BOND      ← operator care (petting) — anti-farmed: mashing yields ~0, consistency wins
//   RESONANCE ← swarm proximity + mood contagion (peer records/moods reaching us)
// Mood is honest too: its flavour follows the dominant *recent* driver (see compute_mood).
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
#define DECAY_MS        3000         // arousal/pulses cool & most stats drift on this cadence
#define PERSIST_MS      60000        // flush stats to NVS at most this often
#define STASIS_IDLE_MS  120000       // no activity this long → encased in amber

// BOND anti-farm: full gain only after a cooldown since the last effective pet; gains scale
// down the sooner you re-pet (so mashing → ~0), and are capped per rolling window. A separate
// slow decay means BOND ebbs on neglect but survives far longer than the sensing stats — it
// rewards consistent attention, not a spam session.
#define PET_COOLDOWN_MS  60000       // < this since last pet → gain scales down toward 0
#define PET_FULL_GAIN    4           // BOND from one well-spaced pet
#define PET_WINDOW_MS    3600000     // rolling hour
#define PET_WINDOW_CAP   12          // max BOND from petting per window
#define BOND_DECAY_MS    300000      // BOND loses 1 per 5 min idle (care persists)

static QueueHandle_t s_sub;
static TaskHandle_t  s_task;

// live state (stats renamed from the old alert/threat/courage; byte order in NVS + on the
// wire is preserved, so this is a relabel + one rewire of BOND's driver, not a break).
static uint8_t  s_forage = 10, s_alertness = 10, s_bond = 10, s_reson = 10;
static uint8_t  s_arousal;            // overall excitement 0..100; decays fast
static uint8_t  s_danger, s_curio;    // transient mood-flavour pulses; decay with arousal
static uint8_t  s_mood = MOOD_CALM;
static bool     s_stasis;
static uint32_t s_last_activity;
static bool     s_dirty;              // stats changed since last persist
static uint32_t s_last_decay, s_last_persist, s_last_pub, s_last_bond_decay;
static vpet_evt_t s_pub_last;         // last published snapshot (change detection)
static uint32_t s_beacon_ms = BEACON_MS_NORMAL;  // heartbeat cadence (CFG_BEACON_MS); 0 = Dark

// BOND anti-farm bookkeeping
static uint32_t s_last_pet_ms;        // 0 = never petted
static uint32_t s_pet_window_start;
static uint8_t  s_pet_window_gain;

// counters (status())
static uint32_t s_pub_count, s_infect_count, s_peer_seen;

// ---- helpers ----------------------------------------------------------------
static void bump(uint8_t* s, int d) {          // clamp to [FLOOR..MAX], flag persist
  int x = (int)*s + d;
  if (x > STAT_MAX) x = STAT_MAX;
  if (x < STAT_FLOOR) x = STAT_FLOOR;
  if ((uint8_t)x != *s) { *s = (uint8_t)x; s_dirty = true; }
}
static void pulse(uint8_t* p, int d) {         // transient 0..100, no persist
  int x = (int)*p + d;
  *p = (uint8_t)(x > 100 ? 100 : (x < 0 ? 0 : x));
}
static void arouse(int d) { pulse(&s_arousal, d); }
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

// Honest mood: flavour follows the dominant *recent* driver, intensity follows arousal.
//   stasis → DORMANT · quiet → CALM · danger-led → ALERT/AGITATED/FIERCE · else discovery
//   pulse → CURIOUS. No hidden stat→mood math; the phone shows this string + a "why" line.
static uint8_t compute_mood(void) {
  if (s_stasis) return MOOD_DORMANT;
  if (s_arousal < 12) return MOOD_CALM;
  if (s_danger >= s_curio && s_danger > 0) {
    if (s_arousal >= 60) return MOOD_FIERCE;
    if (s_arousal >= 30) return MOOD_AGITATED;
    return MOOD_ALERT;
  }
  if (s_curio > 0) return MOOD_CURIOUS;
  return MOOD_CALM;
}

static void snapshot(vpet_evt_t* v) {
  v->mood = compute_mood();
  v->forage = s_forage; v->alertness = s_alertness;
  v->bond = s_bond; v->resonance = s_reson;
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
// Byte layout is unchanged from the pre-rework packing (b0=forage, b1=alertness, b2=bond,
// b3=resonance), so a unit that saved under the old names loads its values here intact.
static void persist_load(void) {
  uint32_t p = config_get_u32(CFG_VPET_STATS, 0);
  if (p == 0) return;                          // unset (stats always >= FLOOR) → defaults
  s_forage = p & 0xFF;          s_alertness = (p >> 8)  & 0xFF;
  s_bond   = (p >> 16) & 0xFF;  s_reson     = (p >> 24) & 0xFF;
  ESP_LOGI(TAG, "loaded stats F%u A%u B%u R%u", s_forage, s_alertness, s_bond, s_reson);
}
static void persist_save(void) {
  uint32_t p = s_forage | ((uint32_t)s_alertness << 8) |
               ((uint32_t)s_bond << 16) | ((uint32_t)s_reson << 24);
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
    bump(&s_alertness, +5); arouse(+20); pulse(&s_danger, +25);
  } else if (o->kind == OBS_CSI_EVENT) {
    bump(&s_alertness, +3); arouse(+15); pulse(&s_danger, +18);   // something moved nearby
  } else {
    bump(&s_forage, +2); arouse(+8); pulse(&s_curio, +12);        // a discovery — nectar
  }
}

static void on_peer_mood(const vpet_evt_t* v) {
  // Mood contagion: a more-excited neighbour pulls our arousal up (infection only excites —
  // a calm peer never drags an alert BEE down). Presence lifts Resonance; a neighbour that
  // smells danger sharpens our Alertness (and briefly tints our mood toward danger).
  s_infect_count++;
  bump(&s_reson, +2);
  uint8_t pa = v->stasis ? 0 : mood_to_arousal(v->mood);
  if (pa > s_arousal) arouse((pa - s_arousal) / 4 + 1);
  if (v->alertness > s_alertness + 20) { bump(&s_alertness, +2); pulse(&s_danger, +6); }
}

// Operator care (petting). Anti-farmed: gain scales with time since the last pet (mashing
// inside the cooldown yields ~0) and is capped per rolling window. Petting drives BOND and
// nothing else — it is care, not a sensing event, so it must NOT pulse the discovery/danger
// flavours. (It used to pulse s_curio "to read warm", but that made a pet surface as CURIOUS
// / "foraging" on the phone — dishonest. The warmth now lives in the rising BOND bar + the
// app's heart burst; the mood ring stays whatever the bee's real sensing says it is.)
static void on_pet(uint32_t now) {
  if (now - s_pet_window_start >= PET_WINDOW_MS) { s_pet_window_start = now; s_pet_window_gain = 0; }
  uint32_t since = s_last_pet_ms ? (now - s_last_pet_ms) : PET_COOLDOWN_MS;
  int gain = since >= PET_COOLDOWN_MS
               ? PET_FULL_GAIN
               : (int)((uint32_t)PET_FULL_GAIN * since / PET_COOLDOWN_MS);
  if (s_pet_window_gain + gain > PET_WINDOW_CAP) gain = PET_WINDOW_CAP - s_pet_window_gain;
  if (gain < 0) gain = 0;
  if (gain > 0) { bump(&s_bond, +gain); s_pet_window_gain += gain; }
  s_last_pet_ms = now;
  arouse(+6);   // a small liveliness blip only; no flavour pulse, so mood stays honest (CALM)
}

static void handle_event(const evt_t* e) {
  uint32_t now = millis();
  if (e->topic & TOPIC_OBSERVATION) { on_observation(e); mark_active(now); }
  else if (e->topic & TOPIC_VPET) {
    if (e->origin_id == 0) return;               // our own echo — ignore
    on_peer_mood(&e->u.vpet); mark_active(now);
  } else if (e->topic & TOPIC_CONFIG) {
    if (e->u.config.key == CFG_BEACON_MS) s_beacon_ms = (uint32_t)e->u.config.value;
  } else if (e->topic & TOPIC_COMMAND) {
    if (e->u.command.op == CMD_VPET_INTERACT) { on_pet(now); mark_active(now); }
  }
}

static void decay(uint32_t now) {
  arouse(-5);
  pulse(&s_danger, -6); pulse(&s_curio, -6);
  // gentle drift toward the floor so an idle-but-awake BEE mellows without ever dying.
  bump(&s_forage, -1); bump(&s_alertness, -1); bump(&s_reson, -1);
  // BOND ebbs far more slowly — a well-tended bee stays bonded across a quiet stretch.
  if (now - s_last_bond_decay >= BOND_DECAY_MS) { bump(&s_bond, -1); s_last_bond_decay = now; }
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
    if (!s_stasis && now - s_last_decay >= DECAY_MS) { decay(now); s_last_decay = now; }

    // Heartbeat cadence is the Stealth-Mode knob (CFG_BEACON_MS): a genuine mood change always
    // republishes (phone stays live); the unchanged-state beacon fires every s_beacon_ms, and
    // s_beacon_ms == 0 (Dark) skips it. gossip separately declines to originate frames in Dark,
    // so a Dark BEE goes silent on the mesh while its own phone view keeps updating.
    vpet_evt_t cur; snapshot(&cur);
    bool changed   = memcmp(&cur, &s_pub_last, sizeof(cur)) != 0;
    bool heartbeat = s_beacon_ms != 0 && now - s_last_pub >= s_beacon_ms;
    if (changed || heartbeat) publish_state(now);

    if (s_dirty && now - s_last_persist >= PERSIST_MS) { persist_save(); s_last_persist = now; }
  }
}

// ---- module vtable ----------------------------------------------------------
static bool vpet_init(void) {
  s_sub = bus_subscribe(TOPIC_OBSERVATION | TOPIC_VPET | TOPIC_COMMAND | TOPIC_CONFIG, 64);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  persist_load();
  s_beacon_ms = config_get_u32(CFG_BEACON_MS, BEACON_MS_NORMAL);
  s_last_activity = millis();
  return true;
}

static void vpet_start(void) {
  xTaskCreatePinnedToCore(vpet_task, "vpet", 4096, NULL, 4, &s_task, 1);
  ESP_LOGI(TAG, "hatched F%u A%u B%u R%u", s_forage, s_alertness, s_bond, s_reson);
}

static void vpet_stop(void) {
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
  if (s_dirty) persist_save();
}

static cJSON* vpet_status(void) {
  static const char* names[] = {"dormant","calm","curious","alert","agitated","fierce"};
  cJSON* j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "mood", names[s_mood <= MOOD_FIERCE ? s_mood : 1]);
  cJSON_AddNumberToObject(j, "forage",    s_forage);
  cJSON_AddNumberToObject(j, "alertness", s_alertness);
  cJSON_AddNumberToObject(j, "bond",      s_bond);
  cJSON_AddNumberToObject(j, "reson",     s_reson);
  cJSON_AddNumberToObject(j, "arous",     s_arousal);
  cJSON_AddBoolToObject(j,   "amber",     s_stasis);
  cJSON_AddNumberToObject(j, "beacon_ms", s_beacon_ms);   // current Stealth cadence
  cJSON_AddNumberToObject(j, "infect",    s_infect_count); // peer moods that reached us
  cJSON_AddNumberToObject(j, "peers",     s_peer_seen);    // peer observations seen
  return j;
}

extern const bee_module_t mod_vpet;
const bee_module_t mod_vpet = {
  "vpet",
  0,                                   // no radio, no PSRAM — a pure bus citizen
  vpet_init, vpet_start, vpet_stop, nullptr, vpet_status,
};
