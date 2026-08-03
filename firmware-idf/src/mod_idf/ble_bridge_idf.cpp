// mod_idf/ble_bridge_idf — the Queen link (ARCHITECTURE §2.11 / §7), pure-IDF NimBLE port of
// mod/ble_bridge. Byte-for-byte identical GATT contract (services, characteristics, chunked
// ScanStream, WRITE_ENC gating, weapon-gate refusal) as the dual-stack NimBLE-Arduino build —
// only the host-API plumbing differs. See ../../firmware/src/mod/ble_bridge/ble_bridge.cpp for
// the design commentary; this file mirrors it against ble_gatts_*/ble_gap_* + ble_host.
#include <string.h>
#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_store.h"   // ble_store_util_delete_peer (repeat-pairing recovery)
#include "host/ble_sm.h"      // ble_sm_inject_io (passkey display injection)
#include "services/gap/ble_svc_gap.h"
#include "os/os_mbuf.h"
#include "mod_idf/ble_host.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "core/netscan_target.h"
#include "core/radio.h"
#include "core/identity.h"
#include "core/msg_box.h"
#include "core/storage.h"
#include "core/claim.h"
#include "proto/tlv.h"
#include "proto/crypto.h"
#include "proto/msg.h"
#include "mod/ble_bridge/ble_uuids.h"
#include "mod/wifi_enum/wifi_enum.h"
#include "mod_idf/ble_scan.h"

static const char* TAG = "ble";

#define BLE_MTU 247
#define BLE_DEFAULT_MTU 23

static inline uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

// Pack a NimBLE identity address into the claim owner format ([0]=addr_type, [1..6]=address).
static inline void pack_id_addr(const ble_addr_t* a, uint8_t out[7]) {
  out[0] = a->type;
  memcpy(out + 1, a->val, 6);
}

static void start_advertising(void);   // defined below; used by the SetName/Release handlers

// ---- connection / link state ------------------------------------------------
static QueueHandle_t     s_sub;
static TaskHandle_t      s_task;
static volatile bool     s_connected;
static volatile uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static volatile uint16_t s_conn_mtu;         // negotiated ATT MTU (0 until exchanged)
static volatile uint32_t s_conn_ms;          // now_ms() at connect — resync fallback timer
static volatile bool     s_resync_started;
static volatile bool     s_scan_subscribed;

// GATT value handles (filled by ble_gatts_add_svcs).
static uint16_t h_scanstream, h_status, h_netscan_stat, h_metrics, h_battery, h_vpet_stats,
                h_msgstream, h_msgstatus;

// ---- M6: reliable directed messaging (delivery ACK + retry + SD store-and-forward) ----------
// Sender: each sent DATA frame is held in a pending table and rebroadcast on a backoff until the
// recipient ACKs (or we give up → MsgStatus failed). Receiver: a DATA is delivered to the phone
// (or durably queued to SD when the phone is away) then ACKed; a (src,msg_id) delivered-set dedups
// retries so a re-sent DATA re-ACKs but is never delivered twice.
#define PENDING_MAX     8
#define RETRY_MAX       5
#define RETRY_BASE_MS   4000
typedef struct {
  bool     used;
  uint16_t dest, msg_id;
  uint8_t  frame[MSG_FRAME_MAX];
  uint16_t flen;
  uint8_t  tries;
  uint32_t next_ms;
} pending_t;
static pending_t s_pending[PENDING_MAX];

#define DELIVERED_CAP   32
typedef struct { bool used; uint16_t src, msg_id; } delivered_t;
static delivered_t s_delivered[DELIVERED_CAP];
static uint8_t     s_delivered_head;

#define MSG_STATE_DELIVERED 0x00
#define MSG_STATE_FAILED    0x01

static volatile bool s_sdq_drain;   // set on phone connect → flush the SD queue to MsgStream

// ---- Replay cache (late-connect blindness fix; see dual-stack original) ------
#define CACHE_AP_CAP   2048
#define CACHE_BLE_CAP  512
#define CACHE_MISC_CAP 512
typedef struct { bool used; uint16_t origin; bee_observation_t obs; } cache_ent_t;
static cache_ent_t* s_cache_ap;
static cache_ent_t* s_cache_ble;
static cache_ent_t* s_cache_misc;

// Peer operator names (TLV_NAME) learned from gossip, keyed by origin node id — small (peers are
// few), SRAM-resident, upserted. Replayed to a phone on (re)sync so swarm names show immediately.
#define NAME_CACHE_CAP 16
typedef struct { bool used; uint16_t origin; char name[21]; } name_ent_t;
static name_ent_t s_names[NAME_CACHE_CAP];
static void name_cache_put(uint16_t origin, const char* name) {
  int free_slot = -1;
  for (int i = 0; i < NAME_CACHE_CAP; i++) {
    if (s_names[i].used && s_names[i].origin == origin) { free_slot = i; break; }
    if (!s_names[i].used && free_slot < 0) free_slot = i;
  }
  if (free_slot < 0) free_slot = 0;      // table full (>16 named peers) → evict slot 0; rare
  s_names[free_slot].used = true;
  s_names[free_slot].origin = origin;
  strncpy(s_names[free_slot].name, name, sizeof(s_names[free_slot].name) - 1);
  s_names[free_slot].name[sizeof(s_names[free_slot].name) - 1] = 0;
}
static volatile bool     s_resync;
static uint32_t          s_resync_cur, s_resync_total;

// Periodic presence re-sweep: after the one-shot connect resync, re-replay the
// cache every SWEEP_MS so APs/devices that have gone quiet get re-pushed with a
// stale age (active=0) and migrate ●ACTIVE → ○SEEN in the app. Without this the
// live stream only ever carries freshly-heard (active=1) records, so the split
// would freeze at connect-time. Present entries re-assert active=1 (app dedups).
#define SWEEP_MS 30000
static uint32_t          s_last_sweep_ms;

static uint32_t obs_hash(uint16_t origin, const bee_observation_t* o) {
  uint32_t h = 2166136261u;
  h ^= origin;  h *= 16777619u;
  h ^= o->kind; h *= 16777619u;
  for (int i = 0; i < 6; i++) { h ^= o->mac[i]; h *= 16777619u; }
  if (o->kind == OBS_PORT) { h ^= o->port.port; h *= 16777619u; }
  return h;
}
static bool obs_same(const cache_ent_t* e, uint16_t origin, const bee_observation_t* o) {
  if (e->origin != origin || e->obs.kind != o->kind) return false;
  if (memcmp(e->obs.mac, o->mac, 6) != 0) return false;
  if (o->kind == OBS_PORT && e->obs.port.port != o->port.port) return false;
  return true;
}
static void cache_wipe(cache_ent_t* tab, uint32_t cap) { if (tab) memset(tab, 0, sizeof(cache_ent_t) * cap); }
// Deferred wipe flags: gatt_access runs on the NimBLE host task, but the caches are
// owned by ble_task (core 1). Set here, wiped there — same pattern as *_request_clear().
static volatile bool s_wipe_ap_req = false;
static volatile bool s_wipe_ble_req = false;
static void cache_into(cache_ent_t* tab, uint32_t cap, uint16_t origin, const bee_observation_t* o) {
  if (!tab) return;
  uint32_t start = obs_hash(origin, o) & (cap - 1);
  for (uint32_t i = 0; i < cap; i++) {
    cache_ent_t* e = &tab[(start + i) & (cap - 1)];
    if (!e->used)               { e->used = true; e->origin = origin; e->obs = *o; return; }
    if (obs_same(e, origin, o)) { e->obs = *o; return; }
  }
}
static void cache_put(uint16_t origin, const bee_observation_t* o) {
  switch (o->kind) {
    case OBS_WIFI_AP: case OBS_WIFI_STA: cache_into(s_cache_ap,  CACHE_AP_CAP,  origin, o); break;
    case OBS_BLE_DEV:                    cache_into(s_cache_ble, CACHE_BLE_CAP, origin, o); break;
    default:                             cache_into(s_cache_misc, CACHE_MISC_CAP, origin, o); break;
  }
}

// ---- ScanStream chunk builder (§7.2) ----------------------------------------
static uint8_t  s_payload[BLE_MTU];
static uint16_t s_plen;
static uint8_t  s_chunk_seq;
static uint16_t s_cur_origin;

static uint16_t crc16(const uint8_t* d, uint16_t n) {
  uint16_t c = 0xFFFF;
  for (uint16_t i = 0; i < n; i++) {
    c ^= (uint16_t)d[i] << 8;
    for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (c << 1) ^ 0x1021 : (c << 1);
  }
  return c;
}
static uint16_t tlv_room(void) {
  uint16_t mtu = s_conn_mtu ? s_conn_mtu : BLE_DEFAULT_MTU;
  uint16_t room = (mtu - 3) - 6;
  return room > sizeof(s_payload) ? sizeof(s_payload) : room;
}

// Notify one flat buffer on a value handle (no-op when disconnected). Consumes an mbuf.
static void notify_raw(uint16_t val_handle, const void* data, uint16_t len) {
  if (!s_connected) return;
  struct os_mbuf* om = ble_hs_mbuf_from_flat(data, len);
  if (!om) return;
  ble_gatts_notify_custom(s_conn_handle, val_handle, om);
}

static void flush_chunk(void) {
  if (!s_connected || s_plen == 0) { s_plen = 0; s_cur_origin = 0; return; }
  uint8_t frame[BLE_MTU + 8];
  uint16_t crc = crc16(s_payload, s_plen);
  frame[0] = CHUNK_MORE;
  frame[1] = s_chunk_seq++;
  frame[2] = 0xFF; frame[3] = 0xFF;
  frame[4] = crc & 0xFF; frame[5] = crc >> 8;
  memcpy(frame + 6, s_payload, s_plen);
  notify_raw(h_scanstream, frame, 6 + s_plen);
  s_plen = 0;
  s_cur_origin = 0;
}

static void emit_origin_marker(uint16_t origin) {
  uint16_t room = tlv_room();
  uint16_t w = tlv_encode_origin(origin, s_payload + s_plen, room - s_plen);
  if (w == 0) { flush_chunk(); w = tlv_encode_origin(origin, s_payload + s_plen, room - s_plen); }
  s_plen += w;
  s_cur_origin = origin;
}
static void ensure_origin(uint16_t origin) {
  if (origin != s_cur_origin) emit_origin_marker(origin);
}
static void add_obs(uint16_t origin, const bee_observation_t* o) {
  ensure_origin(origin);
  uint16_t room = tlv_room();
  uint16_t w = tlv_encode_obs(o, s_payload + s_plen, room - s_plen, now_ms());
  if (w == 0) { flush_chunk(); ensure_origin(origin); w = tlv_encode_obs(o, s_payload + s_plen, room - s_plen, now_ms()); }
  s_plen += w;
}
static void add_vpet(uint16_t origin, const vpet_evt_t* v) {
  ensure_origin(origin);
  uint16_t room = tlv_room();
  uint16_t w = tlv_encode_vpet(v, s_payload + s_plen, room - s_plen);
  if (w == 0) { flush_chunk(); ensure_origin(origin); w = tlv_encode_vpet(v, s_payload + s_plen, room - s_plen); }
  s_plen += w;
}
static void add_name(uint16_t origin, const char* name) {
  ensure_origin(origin);
  uint16_t room = tlv_room();
  uint16_t w = tlv_encode_name(origin, name, s_payload + s_plen, room - s_plen);
  if (w == 0) { flush_chunk(); ensure_origin(origin); w = tlv_encode_name(origin, name, s_payload + s_plen, room - s_plen); }
  s_plen += w;
}

// ---- Cached last-values for READ access on the notify characteristics --------
static uint8_t  s_status_buf[3];      static uint16_t s_status_len;
static uint8_t  s_netstat_buf[11+33]; static uint16_t s_netstat_len;
static uint8_t  s_metrics_buf[12];    static uint16_t s_metrics_len;
static uint8_t  s_battery_buf[1] = {100};
static uint8_t  s_vpet_buf[6];        static uint16_t s_vpet_len;

static void notify_vpet(const vpet_evt_t* v) {
  uint8_t b[6] = { v->mood, v->forage, v->alertness, v->bond, v->resonance, v->stasis };
  memcpy(s_vpet_buf, b, 6); s_vpet_len = 6;
  notify_raw(h_vpet_stats, b, 6);
}
static void notify_netscan_status(const netscan_status_t* s) {
  uint8_t b[11 + 33];
  b[0] = s->state; b[1] = s->reason;
  b[2] = s->hosts & 0xFF; b[3] = s->hosts >> 8;
  b[4] = s->ports & 0xFF; b[5] = s->ports >> 8;
  b[6] = s->ip[0]; b[7] = s->ip[1]; b[8] = s->ip[2]; b[9] = s->ip[3];
  uint8_t slen = (uint8_t)strnlen(s->ssid, 32);
  b[10] = slen; memcpy(b + 11, s->ssid, slen);
  memcpy(s_netstat_buf, b, 11 + slen); s_netstat_len = 11 + slen;
  notify_raw(h_netscan_stat, b, 11 + slen);
}
static void notify_telemetry(void) {
  uint8_t m[12];
  uint32_t up = now_ms() / 1000, heap = esp_get_free_heap_size(), drops = bus_dropped();
  memcpy(m, &up, 4); memcpy(m + 4, &heap, 4); memcpy(m + 8, &drops, 4);
  memcpy(s_metrics_buf, m, 12); s_metrics_len = 12;
  notify_raw(h_metrics, m, 12);
  s_battery_buf[0] = 100;
  notify_raw(h_battery, s_battery_buf, 1);
  radio_mode_t rm; uint8_t ch; radio_current(&rm, &ch);
  // Status = {radio mode, channel}. (The former byte 2 capability flags — deauth present / Ducky
  // HID live — went away with the offensive-capability removal.)
  uint8_t st[2] = { (uint8_t)rm, ch };
  memcpy(s_status_buf, st, 2); s_status_len = 2;
  notify_raw(h_status, st, 2);
}

// ---- Directed messaging (MVP #8 + M6 reliable delivery) ----------------------
// AAD for the inner DM seal = the 7-byte cleartext addressing header {dest,src,msg_id,kind}. Both
// ends reconstruct it identically (these fields ride in the clear in the MT_MSG frame), binding the
// ciphertext to its addressing AND its kind — so a DATA frame can't be replayed/mutated into an ACK
// or vice-versa. Kept in one helper so seal (send) and open (recv) can't drift.
static void dm_aad(uint8_t out[7], uint16_t dest, uint16_t src, uint16_t msg_id, uint8_t kind) {
  out[0] = dest & 0xFF;   out[1] = dest >> 8;
  out[2] = src & 0xFF;    out[3] = src >> 8;
  out[4] = msg_id & 0xFF; out[5] = msg_id >> 8;
  out[6] = kind;
}

// Seal one DM frame (DATA or ACK) to `dest` under the pairwise key and pack it. `text`/`tlen` are
// the plaintext (tlen 0 for an ACK). Returns packed length in `out`, or 0 on not-a-friend / seal
// failure. Retries re-emit the byte-identical sealed frame (same nonce) — permitted under GCM
// since the plaintext is identical; a *new* message always draws a fresh nonce here.
static uint16_t dm_seal_frame(uint16_t dest, uint16_t src, uint16_t msg_id, uint8_t kind,
                              const uint8_t* text, uint8_t tlen, uint8_t* out, uint16_t cap) {
  uint8_t key[CRYPTO_DM_KEY_LEN];
  if (!identity_dm_key(dest, key)) return 0;
  uint8_t nonce[MSG_NONCE_LEN]; crypto_random(nonce, MSG_NONCE_LEN);
  uint8_t ct[MSG_TEXT_MAX]; if (tlen) memcpy(ct, text, tlen);
  uint8_t aad[7]; dm_aad(aad, dest, src, msg_id, kind);
  uint8_t tag[MSG_TAG_LEN];
  if (!crypto_dm_seal(key, aad, sizeof(aad), ct, tlen, nonce, tag)) return 0;
  return msg_frame_pack(dest, src, msg_id, kind, nonce, ct, tlen, tag, out, cap);
}

// Send an ACK for `msg_id` back to `peer` (the original sender). src = this BEE (identity_node_id).
static void dm_send_ack(uint16_t peer, uint16_t my_id, uint16_t msg_id) {
  uint8_t frame[MSG_FRAME_MAX];
  uint16_t flen = dm_seal_frame(peer, my_id, msg_id, MSG_KIND_ACK, nullptr, 0, frame, sizeof(frame));
  if (flen) msg_box_tx_push(frame, flen);
}

static void notify_msg_status(uint16_t msg_id, uint8_t state) {
  uint8_t b[3] = { (uint8_t)(msg_id & 0xFF), (uint8_t)(msg_id >> 8), state };
  notify_raw(h_msgstatus, b, 3);   // MsgStatus (0xBEE00505): {msg_id:u16, state:u8}
}

static void notify_msgstream(uint16_t src, uint16_t msg_id, const uint8_t* pt, uint8_t len) {
  // MsgStream body: src_id(u16) msg_id(u16) text_len(u8) text[] — mirrors InboundMsg.parse (msg.dart).
  uint8_t out[5 + MSG_TEXT_MAX];
  out[0] = src & 0xFF;    out[1] = src >> 8;
  out[2] = msg_id & 0xFF; out[3] = msg_id >> 8;
  out[4] = len;
  if (len) memcpy(out + 5, pt, len);
  notify_raw(h_msgstream, out, 5 + len);
}

// ---- sender pending table (retry until ACK) ---------------------------------
static void pending_add(uint16_t dest, uint16_t msg_id, const uint8_t* frame, uint16_t flen) {
  pending_t* slot = nullptr;
  for (int i = 0; i < PENDING_MAX; i++) if (!s_pending[i].used) { slot = &s_pending[i]; break; }
  if (!slot) {                                    // table full → drop the oldest, mark it failed
    slot = &s_pending[0];
    notify_msg_status(slot->msg_id, MSG_STATE_FAILED);
  }
  slot->used = true; slot->dest = dest; slot->msg_id = msg_id;
  memcpy(slot->frame, frame, flen); slot->flen = flen;
  slot->tries = 1; slot->next_ms = now_ms() + RETRY_BASE_MS;
}
static void pending_ack(uint16_t peer, uint16_t msg_id) {
  for (int i = 0; i < PENDING_MAX; i++) {
    pending_t* p = &s_pending[i];
    if (p->used && p->dest == peer && p->msg_id == msg_id) {
      p->used = false;
      notify_msg_status(msg_id, MSG_STATE_DELIVERED);
      return;
    }
  }
}
static void pending_tick(uint32_t now) {
  for (int i = 0; i < PENDING_MAX; i++) {
    pending_t* p = &s_pending[i];
    if (!p->used) continue;
    if ((int32_t)(now - p->next_ms) < 0) continue;
    if (p->tries >= RETRY_MAX) {                  // give up → the app shows "failed"
      p->used = false;
      notify_msg_status(p->msg_id, MSG_STATE_FAILED);
      ESP_LOGW(TAG, "msg id=%u -> %04X: no ack after %u tries — failed", p->msg_id, p->dest, p->tries);
      continue;
    }
    msg_box_tx_push(p->frame, p->flen);           // re-broadcast the identical sealed frame
    p->tries++; p->next_ms = now + RETRY_BASE_MS * p->tries;
  }
}

// ---- receiver delivered-set (dedup retries) ---------------------------------
static bool delivered_seen(uint16_t src, uint16_t msg_id) {
  for (int i = 0; i < DELIVERED_CAP; i++)
    if (s_delivered[i].used && s_delivered[i].src == src && s_delivered[i].msg_id == msg_id) return true;
  return false;
}
static void delivered_mark(uint16_t src, uint16_t msg_id) {
  s_delivered[s_delivered_head].used = true;
  s_delivered[s_delivered_head].src = src;
  s_delivered[s_delivered_head].msg_id = msg_id;
  s_delivered_head = (uint8_t)((s_delivered_head + 1) % DELIVERED_CAP);
}

// ---- SD store-and-forward (durable buffer for an away phone) -----------------
// One file per message named "<src><msgid>.msg" (hex, 8.3) so a re-queued retry overwrites the same
// file → idempotent even across a receiver reboot. Record body = {src:u16, msg_id:u16, len:u8, text}.
#define SDQ_DIR STORAGE_MOUNT_POINT "/msgq"
static void sdq_ensure_dir(void) { if (storage_ready()) mkdir(SDQ_DIR, 0777); }
static bool sdq_push(uint16_t src, uint16_t msg_id, const uint8_t* pt, uint8_t len) {
  if (!storage_ready()) return false;
  char path[64];
  snprintf(path, sizeof(path), "%s/%04X%04X.msg", SDQ_DIR, src, msg_id);
  FILE* f = fopen(path, "wb");
  if (!f) return false;
  uint8_t hdr[5] = { (uint8_t)(src & 0xFF), (uint8_t)(src >> 8),
                     (uint8_t)(msg_id & 0xFF), (uint8_t)(msg_id >> 8), len };
  bool ok = fwrite(hdr, 1, 5, f) == 5 && (len == 0 || fwrite(pt, 1, len, f) == len);
  fclose(f);
  if (ok) ESP_LOGI(TAG, "msg %04X id=%u queued to SD (phone away)", src, msg_id);
  return ok;
}
// Flush queued messages to the (now-connected) phone, deleting each after it notifies. Bounded per
// call; the ble task re-runs until the directory drains.
static void sdq_drain(void) {
  if (!s_connected || !storage_ready()) return;
  DIR* d = opendir(SDQ_DIR);
  if (!d) return;
  struct dirent* de;
  int budget = 16;
  while (budget-- > 0 && (de = readdir(d)) != nullptr) {
    if (de->d_name[0] == '.') continue;
    char path[300];   // SDQ_DIR + '/' + up to NAME_MAX; generous so -Wformat-truncation is happy
    snprintf(path, sizeof(path), "%s/%s", SDQ_DIR, de->d_name);
    FILE* f = fopen(path, "rb");
    if (!f) continue;
    uint8_t buf[5 + MSG_TEXT_MAX];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (n >= 5) {
      uint16_t src = buf[0] | (buf[1] << 8);
      uint16_t mid = buf[2] | (buf[3] << 8);
      uint8_t  len = buf[4];
      if ((size_t)(5 + len) <= n) notify_msgstream(src, mid, buf + 5, len);
    }
    remove(path);
  }
  closedir(d);
}

// Accept an opened inbound DATA message: deliver to the phone if connected, else durably queue to
// SD. Returns false only if we can neither deliver nor queue (no phone AND no SD) — then we do NOT
// ACK, so the sender keeps retrying (and may succeed once the phone returns within its window).
static bool accept_inbound(uint16_t src, uint16_t msg_id, const uint8_t* pt, uint8_t len) {
  if (s_connected) { notify_msgstream(src, msg_id, pt, len); return true; }
  return sdq_push(src, msg_id, pt, len);
}

// A directed frame gossip handed us (addressed to this BEE): unpack → derive the pairwise key →
// open the inner AES-256-GCM seal → dispatch on kind. DATA: dedup, deliver-or-queue, then ACK.
// ACK: clear the matching pending send. Best-effort: a frame from a non-friend (no key) or a bad
// tag is logged and dropped. Runs on the ble task (whether or not a phone is connected).
static void deliver_inbound(const uint8_t* frame, uint16_t len) {
  uint16_t dest, src, msg_id;
  uint8_t  kind, nonce[MSG_NONCE_LEN], ct_len, tag[MSG_TAG_LEN];
  const uint8_t* ct;
  if (!msg_frame_unpack(frame, len, &dest, &src, &msg_id, &kind, nonce, &ct, &ct_len, tag)) return;
  if (ct_len > MSG_TEXT_MAX) return;

  uint8_t key[CRYPTO_DM_KEY_LEN];
  if (!identity_dm_key(src, key)) {              // sender isn't a paired friend → can't derive key
    ESP_LOGW(TAG, "inbound msg from %04X but not a friend — dropped", src);
    return;
  }
  uint8_t pt[MSG_TEXT_MAX];
  if (ct_len) memcpy(pt, ct, ct_len);             // open in place on a copy (ct points into `frame`)
  uint8_t aad[7]; dm_aad(aad, dest, src, msg_id, kind);
  if (!crypto_dm_open(key, aad, sizeof(aad), pt, ct_len, nonce, tag)) {
    ESP_LOGW(TAG, "inbound msg from %04X failed to open (bad tag/key) — dropped", src);
    return;
  }

  if (kind == MSG_KIND_ACK) {                     // delivery receipt for something WE sent to `src`
    pending_ack(src, msg_id);
    ESP_LOGI(TAG, "ack <- %04X id=%u", src, msg_id);
    return;
  }

  // DATA: deliver once (dedup on retries), then ACK so the sender can stop retrying.
  if (!delivered_seen(src, msg_id)) {
    if (!accept_inbound(src, msg_id, pt, ct_len)) {
      ESP_LOGW(TAG, "msg %04X id=%u: no phone/SD to accept — not acking (sender will retry)", src, msg_id);
      return;                                     // don't ACK → sender retries
    }
    delivered_mark(src, msg_id);
  }
  dm_send_ack(src, dest, msg_id);                 // ack: to=src, from=me(dest), same msg_id
}

// ---- GATT access helpers ----------------------------------------------------
static int read_flat(struct ble_gatt_access_ctxt* ctxt, const void* buf, uint16_t len) {
  int rc = os_mbuf_append(ctxt->om, buf, len);
  return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}
static int write_flat(struct ble_gatt_access_ctxt* ctxt, uint8_t* dst, uint16_t max, uint16_t* out) {
  uint16_t plen = OS_MBUF_PKTLEN(ctxt->om);
  if (plen > max) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  int rc = ble_hs_mbuf_to_flat(ctxt->om, dst, max, out);
  return rc == 0 ? 0 : BLE_ATT_ERR_UNLIKELY;
}

// Config keys that are firing gates: NEVER settable over BLE (open-air arming vector). The former
// gated keys (deauth test-mode, USBEE arm) were retired with the offensive-capability removal, so
// no key is gated today. Retained as the hook for any future gated key.
static bool cfg_key_is_gated(uint16_t key) {
  (void)key;
  return false;
}

// ---- access callbacks (one per characteristic; dispatched via .arg id) -------
enum {
  A_COMMAND = 1, A_CONFIG, A_NETSCAN_TGT, A_STATUS, A_NETSCAN_STAT,
  A_SCANCTRL, A_METRICS, A_BATTERY, A_VPET_STATS, A_VPET_INT,
  A_IDENTITY, A_ADDFRIEND, A_SENDMSG, A_MSGSTREAM, A_MSGSTATUS, A_REMOVEFRIEND,
};

static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt* ctxt, void* arg) {
  (void)conn; (void)attr;
  int which = (int)(intptr_t)arg;
  uint8_t v[4 + MSG_TEXT_MAX]; uint16_t vlen = 0;   // sized for the largest write (SendMsg: dest+msg_id+text)

  switch (which) {
    // ---- reads (serve cached last-notified value) ----
    case A_STATUS:       return read_flat(ctxt, s_status_buf,  s_status_len);
    case A_NETSCAN_STAT: return read_flat(ctxt, s_netstat_buf, s_netstat_len);
    case A_METRICS:      return read_flat(ctxt, s_metrics_buf, s_metrics_len);
    case A_BATTERY:      return read_flat(ctxt, s_battery_buf, 1);
    case A_VPET_STATS:   return read_flat(ctxt, s_vpet_buf,    s_vpet_len);
    case A_IDENTITY: {   // {node_id:u16, pubkey[32]} — the phone renders this as a pairing QR
      if (!identity_ready()) return read_flat(ctxt, "", 0);
      uint8_t idb[2 + CRYPTO_X25519_LEN];
      uint16_t id = identity_node_id();
      idb[0] = id & 0xFF; idb[1] = id >> 8;
      memcpy(idb + 2, identity_pubkey(), CRYPTO_X25519_LEN);
      return read_flat(ctxt, idb, sizeof(idb));
    }
    case A_CONFIG:
      if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) return read_flat(ctxt, "", 0);  // no read payload
      break;

    // ---- writes ----
    default: break;
  }

  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
  int rc = write_flat(ctxt, v, sizeof(v), &vlen);
  if (rc != 0) return rc;

  switch (which) {
    case A_COMMAND: {
      if (vlen < 2) return 0;
      uint16_t op = v[0] | ((uint16_t)v[1] << 8);
      if (op == CMD_CLEAR_APS) { s_wipe_ap_req = true; wifi_enum_request_clear(); return 0; }
      if (op == CMD_CLEAR_BLE) { s_wipe_ble_req = true; ble_scan_request_clear(); return 0; }
      // Owner-only ops. The Command char is WRITE_ENC, so reaching here means the writer holds
      // the encrypted owner bond (a non-owner is terminated before it can write) — no extra check.
      if (op == CMD_SET_NAME) {                       // {op:u16, len:u8, utf8[len≤20]}
        uint8_t nl = (vlen >= 3) ? v[2] : 0;
        if (nl > 20) nl = 20;
        if ((uint16_t)3 + nl > vlen) return 0;        // malformed frame → ignore
        char nm[21]; memcpy(nm, v + 3, nl); nm[nl] = 0;
        claim_set_name(nm);
        start_advertising();                          // refresh GAP/adv name to the new name
        { // tell gossip to broadcast the new self-name to the swarm (origin 0 = us)
          evt_t ne = {}; ne.topic = TOPIC_NAME; ne.origin_id = 0;
          ne.u.name.node_id = identity_node_id();
          strncpy(ne.u.name.name, claim_get()->name, sizeof(ne.u.name.name) - 1);
          bus_publish(TOPIC_NAME, &ne);
        }
        return 0;
      }
      if (op == CMD_RELEASE) {                         // owner unbonds this BEE → UNCLAIMED
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(conn, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        claim_release();
        start_advertising();                          // back to advertising BEE-<code>
        return 0;
      }
      evt_t e = {}; e.topic = TOPIC_COMMAND;
      e.u.command.op = op;
      if (vlen >= 6)  memcpy(&e.u.command.a, v + 2, 4);
      if (vlen >= 10) memcpy(&e.u.command.b, v + 6, 4);
      bus_publish(TOPIC_COMMAND, &e);
      return 0;
    }
    case A_CONFIG: {
      if (vlen < 6) return 0;
      uint16_t key = v[0] | ((uint16_t)v[1] << 8);
      if (cfg_key_is_gated(key)) {
        ESP_LOGW(TAG, "REFUSED config key %u over BLE (ethics gate; set locally only)", key);
        return 0;
      }
      int32_t val; memcpy(&val, v + 2, 4);
      config_set_u32((config_key_t)key, (uint32_t)val);
      return 0;
    }
    case A_NETSCAN_TGT: {
      if (vlen == 0) { netscan_target_clear(); return 0; }
      size_t i = 0;
      uint8_t slen = v[i++];
      if (slen == 0 || slen > 32 || i + slen > vlen) { netscan_target_clear(); return 0; }
      char ssid[33] = {}; memcpy(ssid, v + i, slen); i += slen;
      char pass[64] = {};
      if (i < vlen) {
        uint8_t plen = v[i++];
        if (plen > 63 || i + plen > vlen) { ESP_LOGW(TAG, "bad netscan target frame"); return 0; }
        memcpy(pass, v + i, plen);
      }
      netscan_target_set(ssid, pass);
      ESP_LOGI(TAG, "netscan target set: '%s' (%s)", ssid, pass[0] ? "wpa2" : "open");
      return 0;
    }
    case A_VPET_INT: {
      evt_t e = {}; e.topic = TOPIC_COMMAND; e.u.command.op = CMD_VPET_INTERACT;
      bus_publish(TOPIC_COMMAND, &e);
      return 0;
    }
    case A_ADDFRIEND: {   // {node_id:u16, pubkey[32]} — learn a peer BEE's key (scanned from its QR)
      if (vlen < 2 + CRYPTO_X25519_LEN) return 0;
      uint16_t fid = v[0] | ((uint16_t)v[1] << 8);
      if (identity_add_friend(fid, v + 2)) ESP_LOGI(TAG, "friend added id=%04X (%u total)", fid, identity_friend_count());
      else                                 ESP_LOGW(TAG, "add_friend %04X failed (table full/NVS)", fid);
      return 0;
    }
    case A_REMOVEFRIEND: {   // {node_id:u16} — forget a peer (unpair), reclaiming the NVS slot
      if (vlen < 2) return 0;
      uint16_t fid = v[0] | ((uint16_t)v[1] << 8);
      if (identity_remove_friend(fid)) ESP_LOGI(TAG, "friend removed id=%04X (%u total)", fid, identity_friend_count());
      else                             ESP_LOGW(TAG, "remove_friend %04X: not a friend/NVS", fid);
      return 0;
    }
    case A_SENDMSG: {     // {dest_id:u16, msg_id:u16, text(utf8)} — BEE seals, sends, retries til ACK
      if (vlen < 5) return 0;                 // need dest + msg_id + at least 1 text byte
      uint16_t dest = v[0] | ((uint16_t)v[1] << 8);
      uint16_t mid  = v[2] | ((uint16_t)v[3] << 8);
      uint16_t tlen = vlen - 4;
      if (tlen > MSG_TEXT_MAX) return 0;       // over budget — phone should have rejected it first

      uint16_t src = identity_node_id();
      uint8_t  frame[MSG_FRAME_MAX];
      uint16_t flen = dm_seal_frame(dest, src, mid, MSG_KIND_DATA, v + 4, (uint8_t)tlen, frame, sizeof(frame));
      if (flen == 0) {                         // not a friend / seal failed → tell the app it failed
        ESP_LOGW(TAG, "sendmsg: %04X seal failed (not a friend?)", dest);
        notify_msg_status(mid, MSG_STATE_FAILED);
        return 0;
      }
      msg_box_tx_push(frame, flen);            // first broadcast
      pending_add(dest, mid, frame, flen);     // hold for retry until ACK
      ESP_LOGI(TAG, "sendmsg -> %04X id=%u (%u B)", dest, mid, tlen);
      return 0;
    }
    case A_SCANCTRL: return 0;   // ack-windowed backpressure is a refinement; accept + ignore
  }
  return 0;
}

// ---- UUID storage (128-bit values filled at init; 16-bit battery compile-time) ----
static ble_uuid128_t u_svc_control, u_chr_command, u_chr_config, u_chr_status,
                     u_chr_netscan_tgt, u_chr_netscan_stat, u_svc_scandata, u_chr_scanstream,
                     u_chr_scanctrl, u_svc_telemetry, u_chr_metrics, u_svc_vpet,
                     u_chr_vpet_stats, u_chr_vpet_int, u_svc_messaging, u_chr_identity,
                     u_chr_addfriend, u_chr_removefriend, u_chr_sendmsg, u_chr_msgstream,
                     u_chr_msgstatus;
static const ble_uuid16_t u_chr_battery = BLE_UUID16_INIT(0x2A19);

// WRITE = WRITE | WRITE_ENC on every control write: NimBLE refuses the write (and triggers
// pairing) until the link is encrypted, so commands/config/creds never cross plaintext.
#define F_WENC (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC)
// READ = READ | READ_ENC on every data read. Once a BEE is CLAIMED only the bonded owner holds an
// encrypted link, so scan/status/telemetry/identity reads fail CLOSED for anyone else — fixed and
// independent of the async owner-exclusivity disconnect (which can race an ATT read). While
// UNCLAIMED a central must pair (enter the code) to read too: the code gates reads as well as
// control. Transparent to the Queen app, which always bonds before it reads.
#define F_RENC (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)

// Per-service characteristic tables. In C, a compound literal at file scope has static storage;
// in C++ it has automatic storage even inside a static initializer (GCC 14 -Werror=dangling-
// pointer catches this), so each service's characteristics MUST be a named static array.
static const struct ble_gatt_chr_def s_chrs_control[] = {
  { .uuid = &u_chr_command.u,      .access_cb = gatt_access, .arg = (void*)A_COMMAND,
    .flags = F_WENC },
  { .uuid = &u_chr_config.u,       .access_cb = gatt_access, .arg = (void*)A_CONFIG,
    .flags = F_RENC | F_WENC },
  { .uuid = &u_chr_netscan_tgt.u,  .access_cb = gatt_access, .arg = (void*)A_NETSCAN_TGT,
    .flags = F_WENC },
  { .uuid = &u_chr_status.u,       .access_cb = gatt_access, .arg = (void*)A_STATUS,
    .flags = F_RENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_status },
  { .uuid = &u_chr_netscan_stat.u, .access_cb = gatt_access, .arg = (void*)A_NETSCAN_STAT,
    .flags = F_RENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_netscan_stat },
  { 0 },
};
static const struct ble_gatt_chr_def s_chrs_scandata[] = {
  { .uuid = &u_chr_scanstream.u,   .access_cb = gatt_access, .arg = (void*)A_SCANCTRL,
    .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_scanstream },
  { .uuid = &u_chr_scanctrl.u,     .access_cb = gatt_access, .arg = (void*)A_SCANCTRL,
    .flags = F_WENC },
  { 0 },
};
static const struct ble_gatt_chr_def s_chrs_telemetry[] = {
  { .uuid = &u_chr_battery.u,      .access_cb = gatt_access, .arg = (void*)A_BATTERY,
    .flags = F_RENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_battery },
  { .uuid = &u_chr_metrics.u,      .access_cb = gatt_access, .arg = (void*)A_METRICS,
    .flags = F_RENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_metrics },
  { 0 },
};
static const struct ble_gatt_chr_def s_chrs_vpet[] = {
  { .uuid = &u_chr_vpet_stats.u,   .access_cb = gatt_access, .arg = (void*)A_VPET_STATS,
    .flags = F_RENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_vpet_stats },
  { .uuid = &u_chr_vpet_int.u,     .access_cb = gatt_access, .arg = (void*)A_VPET_INT,
    .flags = F_WENC },
  { 0 },
};
// Messaging service (§7 / MVP #8): Identity READ (a public key + node_id, shown by the owner's app
// as a QR) is now READ_ENC like the other reads — the pubkey isn't secret, but under the claim
// model only the bonded owner reads its BEE. AddFriend + SendMsg are WRITE_ENC (control writes need
// the bonded, encrypted link, same rail as commands); MsgStream notifies decrypted inbound text.
static const struct ble_gatt_chr_def s_chrs_messaging[] = {
  { .uuid = &u_chr_identity.u,     .access_cb = gatt_access, .arg = (void*)A_IDENTITY,
    .flags = F_RENC },
  { .uuid = &u_chr_addfriend.u,    .access_cb = gatt_access, .arg = (void*)A_ADDFRIEND,
    .flags = F_WENC },
  { .uuid = &u_chr_removefriend.u, .access_cb = gatt_access, .arg = (void*)A_REMOVEFRIEND,
    .flags = F_WENC },
  { .uuid = &u_chr_sendmsg.u,      .access_cb = gatt_access, .arg = (void*)A_SENDMSG,
    .flags = F_WENC },
  { .uuid = &u_chr_msgstream.u,    .access_cb = gatt_access, .arg = (void*)A_MSGSTREAM,
    .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_msgstream },
  { .uuid = &u_chr_msgstatus.u,    .access_cb = gatt_access, .arg = (void*)A_MSGSTATUS,
    .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_msgstatus },   // {msg_id:u16, state:u8} (M6)
  { 0 },
};

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
  { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &u_svc_control.u,
    .characteristics = s_chrs_control },
  { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &u_svc_scandata.u,
    .characteristics = s_chrs_scandata },
  { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &u_svc_telemetry.u,
    .characteristics = s_chrs_telemetry },
  { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &u_svc_vpet.u,
    .characteristics = s_chrs_vpet },
  { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &u_svc_messaging.u,
    .characteristics = s_chrs_messaging },
  { 0 },
};

static void fill_uuids(void) {
  u_svc_control      = bee_uuid128(0xBEE00001);
  u_chr_command      = bee_uuid128(0xBEE00101);
  u_chr_config       = bee_uuid128(0xBEE00102);
  u_chr_status       = bee_uuid128(0xBEE00103);
  u_chr_netscan_tgt  = bee_uuid128(0xBEE00104);
  u_chr_netscan_stat = bee_uuid128(0xBEE00105);
  u_svc_scandata     = bee_uuid128(0xBEE00002);
  u_chr_scanstream   = bee_uuid128(0xBEE00201);
  u_chr_scanctrl     = bee_uuid128(0xBEE00202);
  u_svc_telemetry    = bee_uuid128(0xBEE00003);
  u_chr_metrics      = bee_uuid128(0xBEE00302);
  u_svc_vpet         = bee_uuid128(0xBEE00004);
  u_chr_vpet_stats   = bee_uuid128(0xBEE00401);
  u_chr_vpet_int     = bee_uuid128(0xBEE00402);
  u_svc_messaging    = bee_uuid128(0xBEE00005);
  u_chr_identity     = bee_uuid128(0xBEE00501);
  u_chr_addfriend    = bee_uuid128(0xBEE00502);
  u_chr_removefriend = bee_uuid128(0xBEE00506);
  u_chr_sendmsg      = bee_uuid128(0xBEE00503);
  u_chr_msgstream    = bee_uuid128(0xBEE00504);
  u_chr_msgstatus    = bee_uuid128(0xBEE00505);
}

// ---- advertising ------------------------------------------------------------
static int gap_event(struct ble_gap_event* event, void* arg);

static void start_advertising(void) {
  // Re-derive the GAP name from claim state on every (re)advertise so UNCLAIMED (BEE-<code>)
  // ↔ CLAIMED (operator name) transitions — claim, SetName, Release — update the advertised
  // name live without a reboot.
  char namebuf[24];
  claim_gap_name(namebuf, sizeof namebuf);
  ble_svc_gap_device_name_set(namebuf);

  // The 31-byte adv budget can't hold the name AND a 128-bit service UUID (18 B each), so
  // NimBLE-Arduino auto-overflowed into the scan response; raw NimBLE does not. Split it by
  // hand: NAME in the adv packet, the Control service UUID in the SCAN RESPONSE. The Queen
  // app matches on either the "BEE" name prefix OR the Control UUID, so both land.
  const char* name = ble_svc_gap_device_name();

  struct ble_hs_adv_fields fields = {};
  fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
  fields.name = (uint8_t*)name;
  fields.name_len = strlen(name);
  fields.name_is_complete = 1;
  int rc = ble_gap_adv_set_fields(&fields);
  if (rc != 0) { ESP_LOGE(TAG, "adv_set_fields rc=%d", rc); return; }

  struct ble_hs_adv_fields rsp = {};
  static ble_uuid128_t rsp_uuids[1];
  rsp_uuids[0] = u_svc_control;
  rsp.uuids128 = rsp_uuids;
  rsp.num_uuids128 = 1;
  rsp.uuids128_is_complete = 1;
  rc = ble_gap_adv_rsp_set_fields(&rsp);
  if (rc != 0) ESP_LOGW(TAG, "adv_rsp_set_fields rc=%d", rc);   // non-fatal: name alone still matches

  struct ble_gap_adv_params adv = {};
  adv.conn_mode = BLE_GAP_CONN_MODE_UND;
  adv.disc_mode = BLE_GAP_DISC_MODE_GEN;
  rc = ble_gap_adv_start(ble_host_own_addr_type(), NULL, BLE_HS_FOREVER, &adv, gap_event, NULL);
  if (rc != 0) ESP_LOGE(TAG, "adv_start rc=%d", rc);
  else ESP_LOGI(TAG, "advertising as %s", name);
}

static int gap_event(struct ble_gap_event* event, void* arg) {
  (void)arg;
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      if (event->connect.status == 0) {
        s_conn_handle = event->connect.conn_handle;
        s_connected = true;
        s_chunk_seq = 0; s_plen = 0; s_cur_origin = 0;
        s_conn_mtu = 0; s_conn_ms = now_ms();
        s_resync_started = false; s_resync = false; s_scan_subscribed = false;
        s_sdq_drain = true;                  // flush any SD-queued messages to this phone
        {
          struct ble_gap_conn_desc d;
          if (ble_gap_conn_find(event->connect.conn_handle, &d) == 0) {
            ESP_LOGW(TAG, "connect: own_type=%d peer_id_type=%d peer_id=%02x:%02x:%02x:%02x:%02x:%02x bonded=%d enc=%d",
                     d.our_id_addr.type, d.peer_id_addr.type,
                     d.peer_id_addr.val[5], d.peer_id_addr.val[4], d.peer_id_addr.val[3],
                     d.peer_id_addr.val[2], d.peer_id_addr.val[1], d.peer_id_addr.val[0],
                     d.sec_state.bonded, d.sec_state.encrypted);
            // Owner exclusivity: while CLAIMED, only the bonded owner may hold the connection.
            // Gate on the BOND, not an address match: a returning owner is already bonded (NimBLE
            // knows its stored keys at connect, even for an RPA), so it is never wrongly dropped —
            // the address-at-connect check risked exactly that when host-side resolution hadn't run.
            // Any UNBONDED central while CLAIMED is a stranger: drop it (it also can't read anything
            // now that reads are READ_ENC — this just frees the single connection slot). UNCLAIMED
            // lets anyone connect to claim. A non-owner that somehow holds a stale bond is caught on
            // ENC_CHANGE (owner check + bond delete).
            if (claim_get()->claimed && !d.sec_state.bonded) {
              ESP_LOGW(TAG, "unbonded central while claimed — terminating (owner exclusivity)");
              ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
          }
        }
      } else {
        start_advertising();                 // failed connection → keep advertising
      }
      return 0;

    case BLE_GAP_EVENT_ENC_CHANGE: {
      // Diagnostic: did the link encrypt, and was it via a RESTORED bond (bonded=1, no re-pair) or
      // a fresh pairing? status=0 + bonded=1 on a reconnect = NVS bond reuse working.
      struct ble_gap_conn_desc d;
      int frc = ble_gap_conn_find(event->enc_change.conn_handle, &d);
      ESP_LOGW(TAG, "enc_change: status=%d encrypted=%d authenticated=%d bonded=%d key_size=%d",
               event->enc_change.status,
               frc == 0 ? d.sec_state.encrypted : -1,
               frc == 0 ? d.sec_state.authenticated : -1,
               frc == 0 ? d.sec_state.bonded : -1,
               frc == 0 ? d.sec_state.key_size : -1);
      // Claim latch / owner enforcement at authenticated identity (peer_id_addr is resolved by
      // now, even for an RPA). First successful pairing while UNCLAIMED latches this peer as the
      // exclusive owner (trust-on-first-use). If already CLAIMED and this is not the owner, drop.
      if (event->enc_change.status == 0 && frc == 0) {
        uint8_t addr[7]; pack_id_addr(&d.peer_id_addr, addr);
        if (!claim_get()->claimed) {
          if (claim_latch_owner(addr)) ESP_LOGW(TAG, "claim latched — this phone is now the owner");
        } else if (!claim_is_owner(addr)) {
          ESP_LOGW(TAG, "non-owner authenticated while claimed — terminating + dropping its bond");
          ble_store_util_delete_peer(&d.peer_id_addr);   // else a repeat pairer churns NVS/bond slots
          ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
      }
      return 0;
    }

    case BLE_GAP_EVENT_DISCONNECT:
      s_connected = false; s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
      s_conn_mtu = 0; s_resync = false; s_scan_subscribed = false;
      start_advertising();
      return 0;

    case BLE_GAP_EVENT_MTU:
      if (event->mtu.conn_handle == s_conn_handle) {
        s_conn_mtu = event->mtu.value;
        s_resync_started = false; s_resync = false;   // re-arm replay at the real MTU
        ESP_LOGI(TAG, "peer MTU negotiated: %u (tlv room now %u)",
                 event->mtu.value, (event->mtu.value - 3) - 6);
      }
      return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
      if (event->subscribe.attr_handle == h_scanstream) {
        s_scan_subscribed = event->subscribe.cur_notify;   // phone enabled ScanStream notifications
        if (s_scan_subscribed) s_conn_ms = now_ms();       // count the fallback from "listening"
      }
      return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
      // MITM passkey pairing (DisplayOnly): the phone's OS PIN dialog asks for the code the
      // BEE "displays". We have no screen — the code is instead shown in the UNCLAIMED adv name
      // (BEE-<code>) — so we inject the persisted claim code as the displayed passkey. The
      // central must enter that same code for the bond to complete.
      if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
        struct ble_sm_io io = {};
        io.action  = BLE_SM_IOACT_DISP;
        io.passkey = (uint32_t)atoi(claim_get()->code);
        int rc = ble_sm_inject_io(event->passkey.conn_handle, &io);
        ESP_LOGI(TAG, "passkey display injected (rc=%d)", rc);
      }
      return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
      // The peer already has a bond stored here but is pairing again — e.g. the phone forgot its
      // side (app reinstall / "forget device") while our NVS bond persisted. Without handling this,
      // NimBLE SILENTLY REFUSES the re-pair, so the link never encrypts and every WRITE_ENC control
      // write (config/command/creds) is dropped while reads + notifications still work — the link
      // "looks" connected but nothing you set takes. Delete the stale bond and let the fresh pairing
      // proceed so a returning phone can always re-establish an encrypted link.
      struct ble_gap_conn_desc desc;
      if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
        ble_store_util_delete_peer(&desc.peer_id_addr);
      ESP_LOGW(TAG, "repeat pairing — dropped stale bond, retrying");
      return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    default:
      return 0;
  }
}

struct cache_view { cache_ent_t* tab; uint32_t cap; };
static void resync_step(void) {
  // Start of a (re)sync pass: replay cached peer names first so swarm names show immediately on
  // connect instead of waiting for the next ~30 s name beacon. Few entries → fits ahead of obs.
  if (s_resync_cur == 0) {
    for (int i = 0; i < NAME_CACHE_CAP; i++)
      if (s_names[i].used) add_name(s_names[i].origin, s_names[i].name);
  }
  const cache_view views[3] = {
    { s_cache_ap, CACHE_AP_CAP }, { s_cache_ble, CACHE_BLE_CAP }, { s_cache_misc, CACHE_MISC_CAP },
  };
  uint32_t emitted = 0, base = 0;
  for (int vi = 0; vi < 3; vi++) {
    cache_ent_t* tab = views[vi].tab; uint32_t cap = views[vi].cap;
    if (s_resync_cur < base + cap) {
      uint32_t local = s_resync_cur - base;
      while (local < cap && emitted < 48) {
        cache_ent_t* c = tab ? &tab[local] : nullptr;
        if (c && c->used) { add_obs(c->origin, &c->obs); emitted++; s_resync_total++; }
        local++; s_resync_cur++;
      }
      if (emitted >= 48) { flush_chunk(); return; }
    }
    base += cap;
  }
  flush_chunk();
  if (s_resync_cur >= CACHE_AP_CAP + CACHE_BLE_CAP + CACHE_MISC_CAP) {
    s_resync = false;
    ESP_LOGI(TAG, "resync replay complete: %u obs (mtu=%u)", s_resync_total, s_conn_mtu);
    s_resync_total = 0;
  }
}

// ---- worker task (identical pacing to the dual-stack build) ------------------
static void ble_task(void*) {
  evt_t e;
  uint32_t last_flush = 0, last_tel = 0;
  for (;;) {
    if (s_wipe_ap_req)  { cache_wipe(s_cache_ap, CACHE_AP_CAP);   s_wipe_ap_req = false; }
    if (s_wipe_ble_req) { cache_wipe(s_cache_ble, CACHE_BLE_CAP); s_wipe_ble_req = false; }

    if (xQueueReceive(s_sub, &e, pdMS_TO_TICKS(100)) == pdTRUE) {
      if (e.topic & TOPIC_OBSERVATION) { cache_put(e.origin_id, &e.u.obs); add_obs(e.origin_id, &e.u.obs); }
      else if (e.topic & TOPIC_VPET)   { if (e.origin_id == 0) notify_vpet(&e.u.vpet); else add_vpet(e.origin_id, &e.u.vpet); }
      else if (e.topic & TOPIC_NAME)   { // peer name from gossip (origin!=0); our own (origin 0) needs no relay
        if (e.origin_id != 0) { name_cache_put(e.origin_id, e.u.name.name); add_name(e.origin_id, e.u.name.name); }
      }
      else if (e.topic & TOPIC_STATUS) notify_netscan_status(&e.u.ns_status);
    }

    // Drain inbound directed frames gossip parked for us → decrypt → deliver/queue + ACK (DATA) or
    // clear a pending send (ACK). Runs even while the phone is away: an away phone means DATA is
    // queued to SD and still ACKed, and our own outbound ACKs still need to go out via gossip.
    uint8_t mf[MSG_FRAME_MAX]; uint16_t mflen;
    while (msg_box_rx_pop(mf, sizeof(mf), &mflen)) deliver_inbound(mf, mflen);

    uint32_t now = now_ms();
    pending_tick(now);                          // retry unacked sends / fail after RETRY_MAX

    // Phone just (re)connected → flush any messages the SD queue holds for it.
    if (s_connected && s_sdq_drain) { sdq_drain(); s_sdq_drain = false; }

    if (s_connected && s_scan_subscribed && !s_resync_started &&
        (s_conn_mtu != 0 || (now - s_conn_ms) > 3000)) {
      s_resync_started = true; s_resync = true; s_resync_cur = 0;
      s_last_sweep_ms = now;                       // arm the periodic re-sweep off the first replay
    }
    // Periodic presence re-sweep (see SWEEP_MS): re-replay the cache so APs that
    // went quiet get re-pushed as active=0 and drift ●ACTIVE → ○SEEN live.
    if (s_connected && s_scan_subscribed && !s_resync &&
        (now - s_last_sweep_ms) > SWEEP_MS) {
      s_last_sweep_ms = now; s_resync = true; s_resync_cur = 0;
    }
    if (s_resync && s_connected) resync_step();
    if (now - last_flush > 200) { flush_chunk(); last_flush = now; }
    if (now - last_tel  > 2000) { notify_telemetry(); last_tel = now; }
  }
}

// ---- module vtable ----------------------------------------------------------
static void on_ready(void) { start_advertising(); }

static bool ble_init(void) {
  s_sub = bus_subscribe(TOPIC_OBSERVATION | TOPIC_VPET | TOPIC_STATUS | TOPIC_NAME, 64);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }

  s_cache_ap   = (cache_ent_t*)heap_caps_calloc(CACHE_AP_CAP,   sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  s_cache_ble  = (cache_ent_t*)heap_caps_calloc(CACHE_BLE_CAP,  sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  s_cache_misc = (cache_ent_t*)heap_caps_calloc(CACHE_MISC_CAP, sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_cache_ap || !s_cache_ble || !s_cache_misc) ESP_LOGW(TAG, "a replay cache alloc failed — partial late-connect replay");

  if (!ble_host_ensure_init()) { ESP_LOGE(TAG, "nimble host init failed"); return false; }

  fill_uuids();
  int rc = ble_gatts_count_cfg(s_gatt_svcs);
  if (rc != 0) { ESP_LOGE(TAG, "gatts_count_cfg rc=%d", rc); return false; }
  rc = ble_gatts_add_svcs(s_gatt_svcs);
  if (rc != 0) { ESP_LOGE(TAG, "gatts_add_svcs rc=%d", rc); return false; }

  sdq_ensure_dir();                          // create /sdcard/msgq for store-and-forward (if a card)
  ble_host_register_ready(on_ready);         // start advertising once the controller syncs
  return true;
}

static void ble_start(void) {
  xTaskCreatePinnedToCore(ble_task, "ble_bridge", 8192, NULL, 5, &s_task, 1);
  ble_host_start();                          // idempotent host-task launch (shared with ble_scan)
  ESP_LOGI(TAG, "ble_bridge started");
}

static void ble_stop(void) {
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
  if (ble_host_synced()) ble_gap_adv_stop();
}

extern const bee_module_t mod_ble_bridge;
const bee_module_t mod_ble_bridge = {
  "ble_bridge",
  CAP_RADIO_BLE,
  ble_init, ble_start, ble_stop, nullptr, nullptr,
};
