// mod/gossip — the swarm's gossip engine (ARCHITECTURE §4, §2.8).
// In:  local EVT_OBSERVATION (origin 0) from any sensing module; inbound ESP-NOW frames
//      via core/espnow_io.
// Out: sealed ESP-NOW broadcasts of local records; peer records re-published as
//      origin-tagged EVT_OBSERVATION so the local ble_bridge/vpet see swarm data too.
// Owns the §4.1 frame format, the (origin,seq) seen-cache (loop avoidance + novelty),
// and TTL/relay. TX only in mesh windows (espnow_io holds the RADIO_MESH lease). Delete
// this file + its registry line and the swarm simply loses this node's relay — nothing
// else references it or ESP-NOW.
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "core/claim.h"
#include "core/espnow_io.h"
#include "core/msg_box.h"
#include "core/swarm_roster.h"
#include "proto/tlv.h"
#include "proto/crypto.h"
#include "proto/msg.h"
#include <string.h>

static const char* TAG = "gossip";

// ---- §4.1 frame geometry ----------------------------------------------------------
//  0    magic 0xBE
//  1    version(hi4) | flags(lo4)   flags bit0 = encrypted
//  2    msg_type
//  3-4  origin_id (LE)   5-6  seq (LE, 16-bit)   7  ttl   8  hop_count
//  9..  payload (TLV records) ; then [nonce 12][tag 16] when encrypted
// AAD is bytes 0..6 (magic..seq) — the immutable part; ttl/hop mutate on relay and are
// therefore NOT authenticated, so a relayed frame's tag still verifies downstream.
#define GOSSIP_MAGIC   0xBE
#define GOSSIP_VER     1
#define GF_ENCRYPTED   0x01
#define MT_SCAN        0x01
#define HDR_LEN        9
#define AAD_LEN        7
#define DEFAULT_TTL    2
#define TX_PAYLOAD_MAX 200          // 9 hdr + 200 + 28 crypto = 237 ≤ 250
#define FLUSH_MS       500
#define NAME_BEACON_MS 30000        // re-emit our own TLV_NAME this often so a late-joining peer
                                    //   learns it without waiting for the next rename

// ---- seen-cache: direct-mapped (origin,seq)→slot in PSRAM (§4.3). Collisions evict
// (approximate LRU); a rare evicted entry only risks reprocessing a duplicate, which the
// swarm tolerates. 16384 * 4 B = 64 KB, matching the §3.2 budget.
#define SEEN_CAP 16384              // power of two
static uint32_t* s_seen;
static inline uint32_t seen_key(uint16_t origin, uint16_t seq) {
  return ((uint32_t)origin << 16) | seq;
}
static bool seen_insert(uint16_t origin, uint16_t seq) {   // true = novel
  uint32_t k = seen_key(origin, seq);
  uint32_t idx = (k * 2654435761u) >> 18;                  // top 14 bits → 0..16383
  if (s_seen[idx] == k) return false;
  s_seen[idx] = k;
  return true;
}

static QueueHandle_t s_sub;
static TaskHandle_t  s_task;
static uint16_t      s_my_id;
static uint16_t      s_tx_seq;
static uint8_t       s_max_relay_depth = 3;
static uint32_t      s_beacon_ms = BEACON_MS_NORMAL;  // Stealth Mode: 0 = Dark = originate nothing

// pending local records, batched into one frame
static uint8_t  s_pl[TX_PAYLOAD_MAX];
static uint16_t s_pl_len;
static uint32_t s_last_flush;
static uint32_t s_last_name_ms;   // last self-TLV_NAME emission (NAME_BEACON_MS cadence)

// counters (status())
static uint32_t s_tx, s_rx_obs, s_rx_mood, s_rx_msg, s_dup, s_relay, s_authfail;

// Build one gossip frame of `msg_type` around `payload` (≤ TX_PAYLOAD_MAX), swarm-seal it if
// crypto is up, and enqueue for TX. Shared by scan batches (MT_SCAN) and directed messages
// (MT_MSG) so both get identical header/seq/seal handling — only the type byte + body differ.
static void emit_frame(uint8_t msg_type, const uint8_t* payload, uint16_t plen) {
  if (plen == 0 || plen > TX_PAYLOAD_MAX) return;
  uint8_t  frame[HDR_LEN + TX_PAYLOAD_MAX + CRYPTO_OVERHEAD];
  uint16_t seq = s_tx_seq++;
  bool     enc = crypto_available();

  frame[0] = GOSSIP_MAGIC;
  frame[1] = (GOSSIP_VER << 4) | (enc ? GF_ENCRYPTED : 0);
  frame[2] = msg_type;
  frame[3] = s_my_id & 0xFF; frame[4] = s_my_id >> 8;
  frame[5] = seq & 0xFF;     frame[6] = seq >> 8;
  frame[7] = DEFAULT_TTL;
  frame[8] = 0;
  memcpy(frame + HDR_LEN, payload, plen);
  uint16_t flen = HDR_LEN + plen;

  if (enc) {
    // nonce = origin_id(2) | seq(2) | 0(8): unique per (origin,seq) under the swarm key.
    uint8_t nonce[CRYPTO_NONCE_LEN] = {0};
    nonce[0] = s_my_id & 0xFF; nonce[1] = s_my_id >> 8;
    nonce[2] = seq & 0xFF;     nonce[3] = seq >> 8;
    uint8_t tag[CRYPTO_TAG_LEN];
    if (!crypto_seal(frame, AAD_LEN, frame + HDR_LEN, plen, nonce, tag)) return;
    memcpy(frame + flen, nonce, CRYPTO_NONCE_LEN);
    memcpy(frame + flen + CRYPTO_NONCE_LEN, tag, CRYPTO_TAG_LEN);
    flen += CRYPTO_OVERHEAD;
  }

  espnow_io_enqueue_tx(frame, flen);
  seen_insert(s_my_id, seq);        // pre-seed so a relayed echo of ours is dropped
  s_tx++;
}

static void flush_tx(void) {
  if (s_pl_len == 0) return;
  emit_frame(MT_SCAN, s_pl, s_pl_len);
  s_pl_len = 0;
}

// Broadcast one already-DM-sealed directed message (the inner MT_MSG frame from ble_bridge).
// gossip only wraps it in the swarm envelope — it never sees the plaintext.
static void flush_msg(const uint8_t* frame, uint16_t len) { emit_frame(MT_MSG, frame, len); }

static void queue_bytes(const uint8_t* rec, uint16_t n) {
  if (n == 0) return;
  if (s_pl_len + n > TX_PAYLOAD_MAX) flush_tx();
  memcpy(s_pl + s_pl_len, rec, n);
  s_pl_len += n;
}
static void queue_local(const bee_observation_t* o) {
  uint8_t rec[64];
  queue_bytes(rec, tlv_encode_obs(o, rec, sizeof(rec), 0));
}
static void queue_local_vpet(const vpet_evt_t* v) {
  uint8_t rec[8];
  queue_bytes(rec, tlv_encode_vpet(v, rec, sizeof(rec)));
}
// Emit this BEE's own operator name (TLV_NAME) so the whole swarm learns it. Only a CLAIMED,
// named BEE has a name to share; UNCLAIMED ones stay nameless (the phone shows BEE-<code>).
static void queue_local_name(void) {
  const claim_state_t* c = claim_get();
  if (!c->claimed || c->name[0] == 0) return;
  uint8_t rec[24];
  queue_bytes(rec, tlv_encode_name(s_my_id, c->name, rec, sizeof(rec)));
}

static void handle_rx(const espnow_frame_t* f) {
  if (f->len < HDR_LEN || f->buf[0] != GOSSIP_MAGIC) return;
  const uint8_t* h = f->buf;
  if ((h[1] >> 4) != GOSSIP_VER) return;
  uint8_t  flags  = h[1] & 0x0F;
  uint16_t origin = h[3] | (h[4] << 8);
  uint16_t seq    = h[5] | (h[6] << 8);
  uint8_t  ttl    = h[7], hop = h[8];
  if (origin == s_my_id) return;                       // our own frame, echoed back
  if (!seen_insert(origin, seq)) { s_dup++; return; }  // seen → drop, do NOT relay

  uint8_t  pl[ESPNOW_FRAME_MAX];
  uint16_t pl_len;
  if (flags & GF_ENCRYPTED) {
    if (f->len < HDR_LEN + CRYPTO_OVERHEAD) return;
    pl_len = f->len - HDR_LEN - CRYPTO_OVERHEAD;
    const uint8_t* nonce = f->buf + HDR_LEN + pl_len;
    const uint8_t* tag   = nonce + CRYPTO_NONCE_LEN;
    memcpy(pl, f->buf + HDR_LEN, pl_len);
    if (!crypto_open(f->buf, AAD_LEN, pl, pl_len, nonce, tag)) { s_authfail++; return; }
  } else {
    pl_len = f->len - HDR_LEN;
    memcpy(pl, f->buf + HDR_LEN, pl_len);
  }

  // Frame is authenticated (or plaintext-build) and novel: its ESP-NOW source is a swarm
  // sibling we can hear directly. Note it so sensing modules never report it as a discovery.
  swarm_roster_learn(f->src);

  // Directed message (MT_MSG): the swarm-decrypted `pl` is the inner DM frame. It stays opaque
  // to gossip — if it's addressed to us, hand it to ble_bridge (which holds the DM key) to open;
  // otherwise we still relay it blind below. dest_id is the first 2 bytes (proto/msg.h).
  if (h[2] == MT_MSG) {
    if (pl_len >= 2) {
      uint16_t dest = pl[0] | (pl[1] << 8);
      if (dest == s_my_id) msg_box_rx_push(pl, pl_len);   // for us → decrypt on the ble side
    }
    s_rx_msg++;
    if (ttl > 0 && hop < s_max_relay_depth) {              // relay (blind) exactly like MT_SCAN
      espnow_frame_t r = *f;
      r.buf[7] = ttl - 1;
      r.buf[8] = hop + 1;
      espnow_io_enqueue_tx(r.buf, r.len);
      s_relay++;
    }
    return;
  }

  // Re-publish each record locally, stamped with the peer's provenance so it doesn't
  // loop back out (local originators only stamp origin 0) and so ble_bridge/vpet see it.
  // Dispatch on the record type: MOOD → EVT_VPET (mood contagion), else → observation.
  uint16_t off = 0;
  while (off < pl_len) {
    if (pl[off] == TLV_MOOD) {
      vpet_evt_t v; bool produced;
      uint16_t used = tlv_decode_vpet(pl + off, pl_len - off, &v, &produced);
      if (used == 0) break;
      off += used;
      if (!produced) continue;
      evt_t e = {};
      e.topic = TOPIC_VPET; e.origin_id = origin; e.seq = seq; e.u.vpet = v;
      bus_publish(TOPIC_VPET, &e);
      s_rx_mood++;
      continue;
    }
    if (pl[off] == TLV_NAME) {
      uint16_t node; char nm[21]; bool produced;
      uint16_t used = tlv_decode_name(pl + off, pl_len - off, &node, nm, &produced);
      if (used == 0) break;
      off += used;
      if (!produced) continue;
      // Hand the peer's name to the local bus: ble_bridge forwards it to the connected phone.
      // (Multi-hop propagation is the frame relay below, exactly like observations.)
      evt_t e = {};
      e.topic = TOPIC_NAME; e.origin_id = origin; e.seq = seq;
      e.u.name.node_id = node;
      memcpy(e.u.name.name, nm, sizeof(e.u.name.name));
      bus_publish(TOPIC_NAME, &e);
      continue;
    }
    bee_observation_t o; bool produced;
    uint16_t used = tlv_decode_obs(pl + off, pl_len - off, &o, &produced);
    if (used == 0) break;
    off += used;
    if (!produced) continue;
    o.ts_ms = millis();
    evt_t e = {};
    e.topic = TOPIC_OBSERVATION;
    e.origin_id = origin;
    e.seq = seq;
    e.u.obs = o;
    bus_publish(TOPIC_OBSERVATION, &e);
    s_rx_obs++;
  }

  // Relay the original sealed frame (tag covers only the immutable header, so mutating
  // ttl/hop is safe). Goes out on the next mesh window — inherent superframe jitter.
  if (ttl > 0 && hop < s_max_relay_depth) {
    espnow_frame_t r = *f;
    r.buf[7] = ttl - 1;
    r.buf[8] = hop + 1;
    espnow_io_enqueue_tx(r.buf, r.len);
    s_relay++;
  }
}

static void gossip_task(void*) {
  QueueHandle_t rxq = espnow_io_rx_ring();
  espnow_frame_t f;
  for (;;) {
    // Service inbound with a short block so the flush timer still advances when idle.
    if (xQueueReceive(rxq, &f, pdMS_TO_TICKS(50)) == pdTRUE) handle_rx(&f);

    evt_t e;
    while (xQueueReceive(s_sub, &e, 0) == pdTRUE) {
      if (e.topic == TOPIC_CONFIG) {
        if (e.u.config.key == CFG_MAX_RELAY_DEPTH) s_max_relay_depth = (uint8_t)e.u.config.value;
        else if (e.u.config.key == CFG_BEACON_MS)  s_beacon_ms = (uint32_t)e.u.config.value;
        continue;
      }
      if (e.origin_id != 0) continue;                  // only originate locally-sourced state
      if (s_beacon_ms == 0) continue;                  // Stealth Dark: originate no frames (still
                                                       //   listens + relays; phone GATT unaffected)
      if (e.topic == TOPIC_OBSERVATION) queue_local(&e.u.obs);
      else if (e.topic == TOPIC_VPET)   queue_local_vpet(&e.u.vpet);
      // TOPIC_NAME: emit our OWN name only (origin 0, from a CMD_SET_NAME). The origin!=0 guard
      // above already excludes peer names — re-assert it here so this can never self-emit on a
      // received peer name (bus self-delivery would otherwise loop: peer-name RX → self-emit →
      // neighbors → …). Peer names spread via the frame relay, never this reactive path.
      else if (e.topic == TOPIC_NAME && e.origin_id == 0) { queue_local_name(); s_last_name_ms = millis(); }
    }

    // Directed messages (ble_bridge sealed them): emit each promptly as its own MT_MSG frame,
    // not batched with scan records. Beacon-cadence/Stealth gating does NOT apply — a message is
    // an explicit operator action, not periodic presence chatter.
    uint8_t  mf[MSG_FRAME_MAX];
    uint16_t mflen;
    while (msg_box_tx_pop(mf, sizeof(mf), &mflen)) flush_msg(mf, mflen);

    uint32_t now = millis();
    // Slow self-name beacon (gated by Stealth like other originated chatter).
    if (s_beacon_ms != 0 && now - s_last_name_ms > NAME_BEACON_MS) {
      s_last_name_ms = now;
      queue_local_name();
    }
    if (s_pl_len && now - s_last_flush > FLUSH_MS) { flush_tx(); s_last_flush = now; }
  }
}

static bool gossip_init(void) {
  s_seen = (uint32_t*)heap_caps_calloc(SEEN_CAP, sizeof(uint32_t), MALLOC_CAP_SPIRAM);
  if (!s_seen) { ESP_LOGE(TAG, "seen-cache PSRAM alloc failed"); return false; }
  s_sub = bus_subscribe(TOPIC_OBSERVATION | TOPIC_VPET | TOPIC_CONFIG | TOPIC_NAME, 64);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  if (!crypto_init()) ESP_LOGW(TAG, "crypto unavailable → plaintext gossip");
  if (!espnow_io_init()) { ESP_LOGE(TAG, "espnow_io init failed"); return false; }

  uint8_t mac[6] = {0};
  esp_wifi_get_mac(WIFI_IF_STA, mac);
  s_my_id = (mac[4] << 8) | mac[5];
  swarm_roster_learn(mac);   // ensure self is in the roster before ble_scan starts publishing
  s_max_relay_depth = (uint8_t)config_get_u32(CFG_MAX_RELAY_DEPTH, 3);
  s_beacon_ms = config_get_u32(CFG_BEACON_MS, BEACON_MS_NORMAL);

  xTaskCreatePinnedToCore(gossip_task, "gossip", 4096, NULL, 5, &s_task, 1);
  ESP_LOGI(TAG, "init ok id=%04X relay_depth=%u", s_my_id, s_max_relay_depth);
  return true;
}

static void gossip_start(void) { espnow_io_start(); }
static void gossip_stop(void)  { espnow_io_stop(); }

static cJSON* gossip_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddNumberToObject(j, "id", s_my_id);
  cJSON_AddNumberToObject(j, "txf", s_tx);          // frames sent
  cJSON_AddNumberToObject(j, "rxo", s_rx_obs);      // peer observations republished
  cJSON_AddNumberToObject(j, "rxm", s_rx_mood);     // peer moods republished (contagion)
  cJSON_AddNumberToObject(j, "rxg", s_rx_msg);      // directed messages seen (MT_MSG, any dest)
  cJSON_AddNumberToObject(j, "dup", s_dup);
  cJSON_AddNumberToObject(j, "relay", s_relay);
  cJSON_AddNumberToObject(j, "authf", s_authfail);
  cJSON_AddNumberToObject(j, "txd", espnow_io_tx_dropped());
  cJSON_AddNumberToObject(j, "rxd", espnow_io_rx_dropped());
  return j;
}

extern const bee_module_t mod_gossip;
const bee_module_t mod_gossip = {
  "gossip",
  CAP_RADIO_WIFI | CAP_USES_PSRAM,     // ESP-NOW rides the WiFi radio (mesh windows)
  gossip_init, gossip_start, gossip_stop, nullptr, gossip_status,
};
