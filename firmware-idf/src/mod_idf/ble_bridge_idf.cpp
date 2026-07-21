// mod_idf/ble_bridge_idf — the Queen link (ARCHITECTURE §2.11 / §7), pure-IDF NimBLE port of
// mod/ble_bridge. Byte-for-byte identical GATT contract (services, characteristics, chunked
// ScanStream, WRITE_ENC gating, weapon-gate refusal) as the dual-stack NimBLE-Arduino build —
// only the host-API plumbing differs. See ../../firmware/src/mod/ble_bridge/ble_bridge.cpp for
// the design commentary; this file mirrors it against ble_gatts_*/ble_gap_* + ble_host.
#include <string.h>
#include <stdio.h>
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
#include "proto/tlv.h"
#include "proto/crypto.h"
#include "proto/msg.h"
#include "mod/ble_bridge/ble_uuids.h"

static const char* TAG = "ble";

#define BLE_MTU 247
#define BLE_DEFAULT_MTU 23

static inline uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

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
                h_msgstream;

// Directed-message send counter (per-BEE msg_id; display/dedup hint on the phone, proto/msg.h).
static uint16_t s_msg_seq;

// ---- Replay cache (late-connect blindness fix; see dual-stack original) ------
#define CACHE_CAP 512
typedef struct { bool used; uint16_t origin; bee_observation_t obs; } cache_ent_t;
static cache_ent_t*      s_cache;
static volatile bool     s_resync;
static uint32_t          s_resync_cur, s_resync_total;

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
static void cache_put(uint16_t origin, const bee_observation_t* o) {
  if (!s_cache) return;
  uint32_t start = obs_hash(origin, o) & (CACHE_CAP - 1);
  for (uint32_t i = 0; i < CACHE_CAP; i++) {
    cache_ent_t* e = &s_cache[(start + i) & (CACHE_CAP - 1)];
    if (!e->used)               { e->used = true; e->origin = origin; e->obs = *o; return; }
    if (obs_same(e, origin, o)) { e->obs = *o; return; }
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
  uint16_t w = tlv_encode_obs(o, s_payload + s_plen, room - s_plen);
  if (w == 0) { flush_chunk(); ensure_origin(origin); w = tlv_encode_obs(o, s_payload + s_plen, room - s_plen); }
  s_plen += w;
}
static void add_vpet(uint16_t origin, const vpet_evt_t* v) {
  ensure_origin(origin);
  uint16_t room = tlv_room();
  uint16_t w = tlv_encode_vpet(v, s_payload + s_plen, room - s_plen);
  if (w == 0) { flush_chunk(); ensure_origin(origin); w = tlv_encode_vpet(v, s_payload + s_plen, room - s_plen); }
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
  // Byte 2 = capability/mode flags (READ-ONLY): bit0 deauth present (order-only, always fireable),
  // bit1 Ducky (hid) mode live — set means a USBEE RUN will really type, clear means dry-run.
  // The app reads these to drive the STINGER tab; firing is authorized by the app's confirm, not
  // by a flag the phone sets here.
  uint8_t caps = 0x01
               | (config_get_u32(CFG_USB_MODE, 0) == 1 ? 0x02 : 0);
  uint8_t st[3] = { (uint8_t)rm, ch, caps };
  memcpy(s_status_buf, st, 3); s_status_len = 3;
  notify_raw(h_status, st, 3);
}

// ---- Directed messaging (MVP #8) --------------------------------------------
// AAD for the inner DM seal = the 6-byte cleartext addressing header {dest,src,msg_id}. Both ends
// reconstruct it identically (these fields ride in the clear in the MT_MSG frame), binding the
// ciphertext to its addressing. Kept in one helper so seal (send) and open (recv) can't drift.
static void dm_aad(uint8_t out[6], uint16_t dest, uint16_t src, uint16_t msg_id) {
  out[0] = dest & 0xFF;   out[1] = dest >> 8;
  out[2] = src & 0xFF;    out[3] = src >> 8;
  out[4] = msg_id & 0xFF; out[5] = msg_id >> 8;
}

// A directed frame gossip handed us (addressed to this BEE): unpack → derive the pairwise key →
// open the inner AES-256-GCM seal → notify the phone the decrypted text on MsgStream. Best-effort:
// a message from a non-friend (no key) or a bad tag is logged and dropped. Runs on the ble task.
static void deliver_inbound(const uint8_t* frame, uint16_t len) {
  uint16_t dest, src, msg_id;
  uint8_t  nonce[MSG_NONCE_LEN], ct_len, tag[MSG_TAG_LEN];
  const uint8_t* ct;
  if (!msg_frame_unpack(frame, len, &dest, &src, &msg_id, nonce, &ct, &ct_len, tag)) return;
  if (ct_len > MSG_TEXT_MAX) return;

  uint8_t key[CRYPTO_DM_KEY_LEN];
  if (!identity_dm_key(src, key)) {              // sender isn't a paired friend → can't derive key
    ESP_LOGW(TAG, "inbound msg from %04X but not a friend — dropped", src);
    return;
  }
  uint8_t pt[MSG_TEXT_MAX];
  memcpy(pt, ct, ct_len);                         // open in place on a copy (ct points into `frame`)
  uint8_t aad[6]; dm_aad(aad, dest, src, msg_id);
  if (!crypto_dm_open(key, aad, sizeof(aad), pt, ct_len, nonce, tag)) {
    ESP_LOGW(TAG, "inbound msg from %04X failed to open (bad tag/key) — dropped", src);
    return;
  }
  // MsgStream body: src_id(u16) msg_id(u16) text_len(u8) text[] — mirrors InboundMsg.parse (msg.dart).
  uint8_t out[5 + MSG_TEXT_MAX];
  out[0] = src & 0xFF;    out[1] = src >> 8;
  out[2] = msg_id & 0xFF; out[3] = msg_id >> 8;
  out[4] = ct_len;
  memcpy(out + 5, pt, ct_len);
  notify_raw(h_msgstream, out, 5 + ct_len);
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

// Config keys that are firing gates: NEVER settable over BLE (open-air arming vector).
// CFG_USB_MODE is NOT here — it's a modal *port selector* (cdc console/PCAP <-> hid Ducky),
// not a trigger. Selecting hid mode injects nothing; RUN + CFG_USBEE_ARMED still gate that.
// The phone owns the selector so a sealed case needs no BOOT-button gymnastics to pick a mode.
static bool cfg_key_is_gated(uint16_t key) {
  return key == CFG_DEAUTH_TEST_MODE || key == CFG_USBEE_ARMED;
}

// usb.mode is modal: cdc<->hid swaps which controller owns the shared USB PHY (GPIO19/20),
// which only re-binds at boot. So a mode change persists to NVS then reboots to re-enumerate.
// Deferred ~400 ms so the ATT write response flushes first; the phone reconnects (bonded).
static void usbmode_reboot_cb(void*) { esp_restart(); }
static void schedule_usbmode_reboot(void) {
  static esp_timer_handle_t t = nullptr;
  if (t) return;                                    // one-shot; ignore repeat writes mid-reboot
  const esp_timer_create_args_t a = { .callback = &usbmode_reboot_cb, .name = "usbmode" };
  if (esp_timer_create(&a, &t) == 0) esp_timer_start_once(t, 400 * 1000);
}

// ---- access callbacks (one per characteristic; dispatched via .arg id) -------
enum {
  A_COMMAND = 1, A_CONFIG, A_NETSCAN_TGT, A_STATUS, A_NETSCAN_STAT,
  A_SCANCTRL, A_METRICS, A_BATTERY, A_VPET_STATS, A_VPET_INT,
  A_IDENTITY, A_ADDFRIEND, A_SENDMSG, A_MSGSTREAM,
};

static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt* ctxt, void* arg) {
  (void)conn; (void)attr;
  int which = (int)(intptr_t)arg;
  uint8_t v[2 + MSG_TEXT_MAX]; uint16_t vlen = 0;   // sized for the largest write (SendMsg: dest+text)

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
      evt_t e = {}; e.topic = TOPIC_COMMAND;
      if (op == CMD_DEAUTH_FIRE) {
        if (vlen < 16) return 0;                 // full deauth_cmd_t target (16 B), byte-exact
        e.u.deauth.op = op;
        memcpy(e.u.deauth.bssid,  v + 2, 6);
        memcpy(e.u.deauth.client, v + 8, 6);
        e.u.deauth.channel = v[14];
        e.u.deauth.count   = v[15];
      } else {
        e.u.command.op = op;
        if (vlen >= 6)  memcpy(&e.u.command.a, v + 2, 4);
        if (vlen >= 10) memcpy(&e.u.command.b, v + 6, 4);
      }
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
      if (key == CFG_USB_MODE) {
        uint32_t prev = config_get_u32(CFG_USB_MODE, 0);
        config_set_u32(CFG_USB_MODE, (uint32_t)val);
        if ((uint32_t)val != prev) {
          ESP_LOGW(TAG, "usb.mode %u->%u; rebooting to re-enumerate USB", (unsigned)prev, (unsigned)val);
          schedule_usbmode_reboot();
        }
      } else {
        config_set_u32((config_key_t)key, (uint32_t)val);
      }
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
    case A_SENDMSG: {     // {dest_id:u16, text(utf8)} — the BEE seals + sends; plaintext never stored
      if (vlen < 3) return 0;                 // need dest + at least 1 text byte
      uint16_t dest = v[0] | ((uint16_t)v[1] << 8);
      uint16_t tlen = vlen - 2;
      if (tlen > MSG_TEXT_MAX) return 0;       // over budget — phone should have rejected it first
      uint8_t key[CRYPTO_DM_KEY_LEN];
      if (!identity_dm_key(dest, key)) { ESP_LOGW(TAG, "sendmsg: %04X not a friend (pair first)", dest); return 0; }

      uint16_t src = identity_node_id();
      uint16_t mid = ++s_msg_seq;
      uint8_t  nonce[MSG_NONCE_LEN]; crypto_random(nonce, MSG_NONCE_LEN);
      uint8_t  ct[MSG_TEXT_MAX];     memcpy(ct, v + 2, tlen);   // seal in place over the plaintext copy
      uint8_t  aad[6];               dm_aad(aad, dest, src, mid);
      uint8_t  tag[MSG_TAG_LEN];
      if (!crypto_dm_seal(key, aad, sizeof(aad), ct, tlen, nonce, tag)) { ESP_LOGW(TAG, "sendmsg seal failed"); return 0; }

      uint8_t  frame[MSG_FRAME_MAX];
      uint16_t flen = msg_frame_pack(dest, src, mid, nonce, ct, (uint8_t)tlen, tag, frame, sizeof(frame));
      if (flen == 0) return 0;
      if (!msg_box_tx_push(frame, flen)) ESP_LOGW(TAG, "sendmsg: tx ring full — dropped");
      else                               ESP_LOGI(TAG, "sendmsg -> %04X id=%u (%u B)", dest, mid, tlen);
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
                     u_chr_addfriend, u_chr_sendmsg, u_chr_msgstream;
static const ble_uuid16_t u_chr_battery = BLE_UUID16_INIT(0x2A19);

// WRITE = WRITE | WRITE_ENC on every control write: NimBLE refuses the write (and triggers
// pairing) until the link is encrypted, so commands/config/creds never cross plaintext.
#define F_WENC (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC)

// Per-service characteristic tables. In C, a compound literal at file scope has static storage;
// in C++ it has automatic storage even inside a static initializer (GCC 14 -Werror=dangling-
// pointer catches this), so each service's characteristics MUST be a named static array.
static const struct ble_gatt_chr_def s_chrs_control[] = {
  { .uuid = &u_chr_command.u,      .access_cb = gatt_access, .arg = (void*)A_COMMAND,
    .flags = F_WENC },
  { .uuid = &u_chr_config.u,       .access_cb = gatt_access, .arg = (void*)A_CONFIG,
    .flags = BLE_GATT_CHR_F_READ | F_WENC },
  { .uuid = &u_chr_netscan_tgt.u,  .access_cb = gatt_access, .arg = (void*)A_NETSCAN_TGT,
    .flags = F_WENC },
  { .uuid = &u_chr_status.u,       .access_cb = gatt_access, .arg = (void*)A_STATUS,
    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_status },
  { .uuid = &u_chr_netscan_stat.u, .access_cb = gatt_access, .arg = (void*)A_NETSCAN_STAT,
    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_netscan_stat },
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
    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_battery },
  { .uuid = &u_chr_metrics.u,      .access_cb = gatt_access, .arg = (void*)A_METRICS,
    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_metrics },
  { 0 },
};
static const struct ble_gatt_chr_def s_chrs_vpet[] = {
  { .uuid = &u_chr_vpet_stats.u,   .access_cb = gatt_access, .arg = (void*)A_VPET_STATS,
    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_vpet_stats },
  { .uuid = &u_chr_vpet_int.u,     .access_cb = gatt_access, .arg = (void*)A_VPET_INT,
    .flags = F_WENC },
  { 0 },
};
// Messaging service (§7 / MVP #8): Identity is an open READ (a public key + node_id — meant to be
// shared as a QR); AddFriend + SendMsg are WRITE_ENC (control writes need the bonded, encrypted
// link, same rail as commands); MsgStream notifies decrypted inbound text.
static const struct ble_gatt_chr_def s_chrs_messaging[] = {
  { .uuid = &u_chr_identity.u,     .access_cb = gatt_access, .arg = (void*)A_IDENTITY,
    .flags = BLE_GATT_CHR_F_READ },
  { .uuid = &u_chr_addfriend.u,    .access_cb = gatt_access, .arg = (void*)A_ADDFRIEND,
    .flags = F_WENC },
  { .uuid = &u_chr_sendmsg.u,      .access_cb = gatt_access, .arg = (void*)A_SENDMSG,
    .flags = F_WENC },
  { .uuid = &u_chr_msgstream.u,    .access_cb = gatt_access, .arg = (void*)A_MSGSTREAM,
    .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &h_msgstream },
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
  u_chr_sendmsg      = bee_uuid128(0xBEE00503);
  u_chr_msgstream    = bee_uuid128(0xBEE00504);
}

// ---- advertising ------------------------------------------------------------
static int gap_event(struct ble_gap_event* event, void* arg);

static void start_advertising(void) {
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
      } else {
        start_advertising();                 // failed connection → keep advertising
      }
      return 0;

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

    default:
      return 0;
  }
}

// ---- worker task (identical pacing to the dual-stack build) ------------------
static void ble_task(void*) {
  evt_t e;
  uint32_t last_flush = 0, last_tel = 0;
  for (;;) {
    if (xQueueReceive(s_sub, &e, pdMS_TO_TICKS(100)) == pdTRUE) {
      if (e.topic & TOPIC_OBSERVATION) { cache_put(e.origin_id, &e.u.obs); add_obs(e.origin_id, &e.u.obs); }
      else if (e.topic & TOPIC_VPET)   { if (e.origin_id == 0) notify_vpet(&e.u.vpet); else add_vpet(e.origin_id, &e.u.vpet); }
      else if (e.topic & TOPIC_STATUS) notify_netscan_status(&e.u.ns_status);
    }

    // Drain inbound directed messages gossip parked for us → decrypt → notify the phone. Only while
    // connected, so up to MSG_BOX_DEPTH recent messages buffer in the ring for an away phone rather
    // than being popped and lost; older ones drop (best-effort, no ACKs).
    if (s_connected) {
      uint8_t mf[MSG_FRAME_MAX]; uint16_t mflen;
      while (msg_box_rx_pop(mf, sizeof(mf), &mflen)) deliver_inbound(mf, mflen);
    }

    uint32_t now = now_ms();

    if (s_connected && s_scan_subscribed && !s_resync_started &&
        (s_conn_mtu != 0 || (now - s_conn_ms) > 3000)) {
      s_resync_started = true; s_resync = true; s_resync_cur = 0;
    }
    if (s_resync && s_connected && s_cache) {
      uint32_t emitted = 0;
      while (s_resync_cur < CACHE_CAP && emitted < 48) {
        cache_ent_t* c = &s_cache[s_resync_cur++];
        if (c->used) { add_obs(c->origin, &c->obs); emitted++; s_resync_total++; }
      }
      flush_chunk();
      if (s_resync_cur >= CACHE_CAP) {
        s_resync = false;
        ESP_LOGI(TAG, "resync replay complete: %u obs (mtu=%u)", s_resync_total, s_conn_mtu);
        s_resync_total = 0;
      }
    }
    if (now - last_flush > 200) { flush_chunk(); last_flush = now; }
    if (now - last_tel  > 2000) { notify_telemetry(); last_tel = now; }
  }
}

// ---- module vtable ----------------------------------------------------------
static void on_ready(void) { start_advertising(); }

static bool ble_init(void) {
  s_sub = bus_subscribe(TOPIC_OBSERVATION | TOPIC_VPET | TOPIC_STATUS, 64);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }

  s_cache = (cache_ent_t*)heap_caps_calloc(CACHE_CAP, sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_cache) ESP_LOGW(TAG, "replay cache alloc failed — late-connect replay disabled");

  if (!ble_host_ensure_init()) { ESP_LOGE(TAG, "nimble host init failed"); return false; }

  fill_uuids();
  int rc = ble_gatts_count_cfg(s_gatt_svcs);
  if (rc != 0) { ESP_LOGE(TAG, "gatts_count_cfg rc=%d", rc); return false; }
  rc = ble_gatts_add_svcs(s_gatt_svcs);
  if (rc != 0) { ESP_LOGE(TAG, "gatts_add_svcs rc=%d", rc); return false; }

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
