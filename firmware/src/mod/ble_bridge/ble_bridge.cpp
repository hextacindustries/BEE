// mod/ble_bridge — the Queen link (ARCHITECTURE §2.11 / §7).
// GATT peripheral. Consumes EVT_OBSERVATION off the bus, serializes each record with
// the shared TLV vocabulary (proto/tlv), batches into MTU-sized chunks (§7.2), and
// notifies the phone. Phone writes to Command/Config/ScanControl become EVT_COMMAND /
// config sets. BLE runs through the ESP32-S3 coexistence layer (not a radio slice), so
// this module holds no radio lease. Remove it and the BEE runs headless (still scans
// and, later, meshes).
#include <NimBLEDevice.h>
#include <Arduino.h>
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "core/netscan_target.h"
#include "core/radio.h"
#include "proto/tlv.h"
#include "mod/ble_bridge/ble_uuids.h"

static const char* TAG = "ble";

#define BLE_MTU 247

static NimBLEServer*         s_server;
static NimBLECharacteristic* s_scanstream;
static NimBLECharacteristic* s_status;
static NimBLECharacteristic* s_netscan_stat;
static NimBLECharacteristic* s_metrics;
static NimBLECharacteristic* s_battery;
static NimBLECharacteristic* s_vpet_stats;
static QueueHandle_t         s_sub;
static TaskHandle_t          s_task;
static volatile bool         s_connected;
static volatile uint16_t     s_conn_mtu;   // NEGOTIATED ATT MTU for the live link (0 until exchanged)
static volatile uint32_t     s_conn_ms;    // millis() at connect — drives the resync fallback timer
static volatile bool         s_resync_started;  // resync kicked off for the current connection?
static volatile bool         s_scan_subscribed; // phone has enabled ScanStream notifications (CCCD)?

// ---- Replay cache (fixes late-connect blindness). Sensing modules publish an AP/STA/BLE/port
// exactly once — the moment it's novel (novelty-gated), and strong always-visible APs never
// re-publish. A phone that connects after boot would therefore never learn about anything already
// discovered; it only catches the rare refresh re-publish, which systematically skips the most
// reliably-seen networks. So we dedup every observation that flows past — local OR peer — into this
// PSRAM table AS IT ARRIVES, whether or not a phone is connected. On connect (once the MTU is
// known) we replay the whole table into the ScanStream, giving the Queen the full current picture
// immediately, then live deltas as before. Self-contained: no bus republish (that would re-gossip
// the world) and no reach into other modules' tables.
#define CACHE_CAP 512                       // power of two; ~28 KB PSRAM
typedef struct { bool used; uint16_t origin; bee_observation_t obs; } cache_ent_t;
static cache_ent_t*      s_cache;
static volatile bool     s_resync;          // replay in progress (drained by ble_task)
static uint32_t          s_resync_cur;      // replay cursor into s_cache
static uint32_t          s_resync_total;    // records emitted in the current replay (for the log)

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
  if (o->kind == OBS_PORT && e->obs.port.port != o->port.port) return false;   // distinct ports
  return true;
}
// Insert or refresh in place (keep the latest copy so replay shows current RSSI/flags).
// Open-addressing, MAC-keyed; drops on full (MVP — CACHE_CAP sits well above a room's device
// count, LRU is a later refinement).
static void cache_put(uint16_t origin, const bee_observation_t* o) {
  if (!s_cache) return;
  uint32_t start = obs_hash(origin, o) & (CACHE_CAP - 1);
  for (uint32_t i = 0; i < CACHE_CAP; i++) {
    cache_ent_t* e = &s_cache[(start + i) & (CACHE_CAP - 1)];
    if (!e->used)                    { e->used = true; e->origin = origin; e->obs = *o; return; }
    if (obs_same(e, origin, o))      { e->obs = *o; return; }
  }
}

// ---- ScanStream chunk builder (§7.2). A record never spans two chunks: if the next
// TLV won't fit we flush and start fresh, so the phone can parse each chunk alone.
static uint8_t  s_payload[BLE_MTU];   // TLV area of the current chunk
static uint16_t s_plen;
static uint8_t  s_chunk_seq;
static uint16_t s_cur_origin;         // origin the records in this chunk belong to so far
                                      //   (TLV_ORIGIN attribution; 0 = this BEE, per-chunk default)

static uint16_t crc16(const uint8_t* d, uint16_t n) {
  uint16_t c = 0xFFFF;
  for (uint16_t i = 0; i < n; i++) {
    c ^= (uint16_t)d[i] << 8;
    for (int b = 0; b < 8; b++) c = (c & 0x8000) ? (c << 1) ^ 0x1021 : (c << 1);
  }
  return c;
}

// TLV bytes that fit in one notification: (MTU-3 ATT overhead) - 6 B chunk header.
// Size by the NEGOTIATED connection MTU, never the preferred value: NimBLE truncates a
// notification larger than the link's real ATT_MTU, which corrupts the CRC and makes the
// phone drop the entire chunk — so a phone that negotiates a small MTU would receive almost
// nothing (only chunks tiny enough to survive truncation). Until the MTU exchange completes,
// fall back to the BLE default (23) so early chunks stay safe rather than over-stuffed.
#define BLE_DEFAULT_MTU 23
static uint16_t tlv_room(void) {
  uint16_t mtu = s_conn_mtu ? s_conn_mtu : BLE_DEFAULT_MTU;
  uint16_t room = (mtu - 3) - 6;
  return room > sizeof(s_payload) ? sizeof(s_payload) : room;
}

static void flush_chunk(void) {
  // Each chunk parses standalone, so attribution resets per chunk: the phone assumes origin 0
  // until the first TLV_ORIGIN marker. Reset s_cur_origin here so the next chunk re-emits one.
  if (!s_connected || s_plen == 0) { s_plen = 0; s_cur_origin = 0; return; }
  uint8_t frame[BLE_MTU + 8];
  uint16_t crc = crc16(s_payload, s_plen);
  frame[0] = CHUNK_MORE;               // continuous stream, unknown total
  frame[1] = s_chunk_seq++;
  frame[2] = 0xFF; frame[3] = 0xFF;    // total_chunks = streaming/unknown
  frame[4] = crc & 0xFF; frame[5] = crc >> 8;
  memcpy(frame + 6, s_payload, s_plen);
  s_scanstream->setValue(frame, 6 + s_plen);
  s_scanstream->notify();
  s_plen = 0;
  s_cur_origin = 0;
}

// Emit a TLV_ORIGIN marker so records that follow are attributed to `origin`. Only needed
// when the origin changes; local records (origin 0 at chunk start) need none.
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
  if (w == 0) {                        // didn't fit → flush, re-mark the origin, retry
    flush_chunk(); ensure_origin(origin);
    w = tlv_encode_obs(o, s_payload + s_plen, room - s_plen);
  }
  s_plen += w;
}

// Peer moods (origin != 0) ride the ScanStream as attributed TLV_MOOD records, so the phone
// can show each swarm member's real mood in Swarm Intel. This BEE's own mood goes to the
// dedicated VPet Stats characteristic instead (notify_vpet) — that's the ring on the app.
static void add_vpet(uint16_t origin, const vpet_evt_t* v) {
  ensure_origin(origin);
  uint16_t room = tlv_room();
  uint16_t w = tlv_encode_vpet(v, s_payload + s_plen, room - s_plen);
  if (w == 0) {
    flush_chunk(); ensure_origin(origin);
    w = tlv_encode_vpet(v, s_payload + s_plen, room - s_plen);
  }
  s_plen += w;
}

static void notify_vpet(const vpet_evt_t* v) {
  if (!s_connected) return;
  uint8_t b[6] = { v->mood, v->forage, v->alertness, v->bond, v->resonance, v->stasis };
  s_vpet_stats->setValue(b, 6); s_vpet_stats->notify();
}

// Netscan run state/outcome (mod/netscan → TOPIC_STATUS). Wire layout:
// {state(u8), reason(u8), hosts(u16 LE), ports(u16 LE), ip[4], ssid_len(u8), ssid[ssid_len]}.
static void notify_netscan_status(const netscan_status_t* s) {
  if (!s_connected) return;
  uint8_t b[11 + 33];
  b[0] = s->state; b[1] = s->reason;
  b[2] = s->hosts & 0xFF; b[3] = s->hosts >> 8;
  b[4] = s->ports & 0xFF; b[5] = s->ports >> 8;
  b[6] = s->ip[0]; b[7] = s->ip[1]; b[8] = s->ip[2]; b[9] = s->ip[3];
  uint8_t slen = (uint8_t)strnlen(s->ssid, 32);
  b[10] = slen; memcpy(b + 11, s->ssid, slen);
  s_netscan_stat->setValue(b, 11 + slen); s_netscan_stat->notify();
}

static void notify_telemetry(void) {
  if (!s_connected) return;
  uint8_t m[12];
  uint32_t up = millis() / 1000, heap = ESP.getFreeHeap(), drops = bus_dropped();
  memcpy(m, &up, 4); memcpy(m + 4, &heap, 4); memcpy(m + 8, &drops, 4);
  s_metrics->setValue(m, 12); s_metrics->notify();
  uint8_t batt = 100;                  // placeholder until the power module (step 5)
  s_battery->setValue(&batt, 1); s_battery->notify();
  radio_mode_t rm; uint8_t ch; radio_current(&rm, &ch);
  // Byte 2 = weapon-arm flags so the phone's STINGER tab can render armed/safe honestly:
  // bit0 = deauth gate open, bit1 = usbee gate open (both flipped together by mod/armgate's
  // BOOT button). This is READ-ONLY state — the phone still can't SET these (CfgCb refuses them);
  // it only learns whether the local operator has armed. Older apps read bytes 0-1 and ignore this.
  uint8_t arm = (config_get_bool(CFG_DEAUTH_TEST_MODE, false) ? 0x01 : 0)
              | (config_get_bool(CFG_USBEE_ARMED, false)     ? 0x02 : 0);
  uint8_t st[3] = { (uint8_t)rm, ch, arm };
  s_status->setValue(st, 3); s_status->notify();
}

static void ble_task(void*) {
  evt_t e;
  uint32_t last_flush = 0, last_tel = 0;
  for (;;) {
    if (xQueueReceive(s_sub, &e, pdMS_TO_TICKS(100)) == pdTRUE) {
      if (e.topic & TOPIC_OBSERVATION) {
        cache_put(e.origin_id, &e.u.obs);                   // remember for late-connect replay
        add_obs(e.origin_id, &e.u.obs);                     // local + peer scans → phone
      }
      else if (e.topic & TOPIC_VPET) {
        if (e.origin_id == 0) notify_vpet(&e.u.vpet);       // this BEE → dedicated ring char
        else add_vpet(e.origin_id, &e.u.vpet);              // peer mood → attributed scan-stream record
      }
      else if (e.topic & TOPIC_STATUS) notify_netscan_status(&e.u.ns_status);  // netscan progress/outcome
    }
    uint32_t now = millis();

    // Kick off a replay once per connection, but ONLY after the phone has enabled ScanStream
    // notifications — a notify sent before the CCCD write is silently dropped by the stack, so an
    // MTU-triggered replay races ahead of the app's subscription and vanishes. Wait for the real
    // MTU too (so chunks are sized right), or a 3 s fallback if no MTU-change event ever arrives.
    if (s_connected && s_scan_subscribed && !s_resync_started &&
        (s_conn_mtu != 0 || (now - s_conn_ms) > 3000)) {
      s_resync_started = true; s_resync = true; s_resync_cur = 0;
    }
    // Drain a slice of the cache into the stream, paced across ticks so we never overrun the
    // controller's notify buffers. One flush per slice bounds each burst (~48 records/100 ms).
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

// ---- GATT callbacks ---------------------------------------------------------
class SrvCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, ble_gap_conn_desc*) override {
    s_connected = true; s_chunk_seq = 0; s_plen = 0; s_cur_origin = 0;
    s_conn_mtu = 0;                       // renegotiated per connection; onMTUChange fills it in
    s_conn_ms = millis();                 // start the resync fallback timer
    s_resync_started = false; s_resync = false;   // arm a fresh replay for this phone
    s_scan_subscribed = false;            // wait for the phone to enable notifications before replay
  }
  void onDisconnect(NimBLEServer*) override {
    s_connected = false; s_conn_mtu = 0; s_resync = false; s_scan_subscribed = false;
    NimBLEDevice::startAdvertising();
  }
  // Fires when the ATT MTU exchange completes — the ONLY place we learn the link's real MTU.
  void onMTUChange(uint16_t mtu, ble_gap_conn_desc*) override {
    s_conn_mtu = mtu;
    // (Re-)arm the replay at the negotiated size. Phones often exchange MTU a beat AFTER
    // connecting; if the fallback already replayed at the 23-byte default, records bigger than a
    // 14-byte chunk were dropped — so redo it now that we know the real MTU. Deduped on the phone,
    // so a double replay is harmless.
    s_resync_started = false; s_resync = false;
    ESP_LOGI(TAG, "peer MTU negotiated: %u (tlv room now %u)", mtu, (mtu - 3) - 6);
  }
};

// ScanStream subscription gate. The phone writing the CCCD (enabling notifications) is the only
// signal that it's actually listening — replaying the cache before this drops the whole burst.
// Restart the fallback timer from here so it counts from "listening", not from raw connect.
class ScanStreamCb : public NimBLECharacteristicCallbacks {
  void onSubscribe(NimBLECharacteristic*, ble_gap_conn_desc*, uint16_t subValue) override {
    s_scan_subscribed = (subValue & 0x0001) != 0;   // bit0 = notifications enabled
    if (s_scan_subscribed) s_conn_ms = millis();
  }
};

// Phone control op → EVT_COMMAND (handlers live in the target modules).
class CmdCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c) override {
    std::string v = c->getValue();
    if (v.size() < 2) return;
    uint16_t op = (uint8_t)v[0] | ((uint8_t)v[1] << 8);
    evt_t e = {};
    e.topic = TOPIC_COMMAND;
    if (op == CMD_DEAUTH_FIRE) {
      // The deauth arm carries a full target — its wire layout MUST match deauth_cmd_t
      // byte-for-byte (op, bssid[6], client[6], channel, count = 16 B), NOT the generic
      // command_evt_t {op,a,b} layout, or do_fire reads the target from the wrong offsets
      // (and the audit log prints a target that never went on air).
      if (v.size() < 16) return;
      e.u.deauth.op = op;
      memcpy(e.u.deauth.bssid,  v.data() + 2, 6);
      memcpy(e.u.deauth.client, v.data() + 8, 6);
      e.u.deauth.channel = (uint8_t)v[14];
      e.u.deauth.count   = (uint8_t)v[15];
    } else {
      e.u.command.op = op;
      if (v.size() >= 6)  memcpy(&e.u.command.a, v.data() + 2, 4);
      if (v.size() >= 10) memcpy(&e.u.command.b, v.data() + 6, 4);
    }
    bus_publish(TOPIC_COMMAND, &e);
  }
};

// Config keys that are FIRING gates: NEVER settable over this encrypted CONFIG
// characteristic — otherwise a bonded phone could arm a weapon with no physically-present
// operator. CFG_USB_MODE is deliberately NOT gated: it's a modal *port selector*
// (cdc console/PCAP <-> hid Ducky), not a trigger. Selecting hid mode injects nothing —
// RUN + CFG_USBEE_ARMED still gate actual keystrokes. The phone owns the selector so a
// sealed hex case doesn't need a BOOT-button press to pick PCAP vs Ducky.
static bool cfg_key_is_gated(uint16_t key) {
  return key == CFG_DEAUTH_TEST_MODE   // deauth firing gate
      || key == CFG_USBEE_ARMED;      // USBEE arm gate (RUN order still rides BLE; arm doesn't)
}

// usb.mode is modal: cdc<->hid swaps which controller owns the shared USB PHY (GPIO19/20),
// which only re-binds at boot. A mode change persists to NVS then reboots to re-enumerate.
// Deferred ~400 ms so the ATT write response flushes first; the bonded phone reconnects.
static void usbmode_reboot_cb(void*) { esp_restart(); }
static void schedule_usbmode_reboot() {
  static esp_timer_handle_t t = nullptr;
  if (t) return;                                    // one-shot; ignore repeat writes mid-reboot
  const esp_timer_create_args_t a = { .callback = &usbmode_reboot_cb, .name = "usbmode" };
  if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, 400 * 1000);
}

// Phone config write → NVS set (config_set publishes EVT_CONFIG itself).
class CfgCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c) override {
    std::string v = c->getValue();
    if (v.size() < 6) return;
    uint16_t key = (uint8_t)v[0] | ((uint8_t)v[1] << 8);
    if (cfg_key_is_gated(key)) {                       // reject remote arming of a weapon gate
      ESP_LOGW(TAG, "REFUSED config key %u over BLE (ethics gate; set locally only)", key);
      return;
    }
    int32_t val; memcpy(&val, v.data() + 2, 4);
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
  }
};

// VPet Interact write → EVT_COMMAND (vpet handles the stat bump). Any write = a pet.
class IntCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic*) override {
    evt_t e = {};
    e.topic = TOPIC_COMMAND;
    e.u.command.op = CMD_VPET_INTERACT;
    bus_publish(TOPIC_COMMAND, &e);
  }
};

// ScanControl: pagination/ack. MVP streams free-running with a bounded bus queue;
// ack-windowed backpressure (§7.2) is a refinement — accept and ignore for now.
class ScanCtlCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic*) override {}
};

// NetscanTarget write → the RAM-only target store (core/netscan_target). Wire layout:
// {ssid_len(u8), ssid[ssid_len], pass_len(u8), pass[pass_len]}. The operator picked a
// network + key in the app; netscan reads this at scan start (bypassing OPEN-only auto).
// An empty write (or ssid_len 0) clears the target. The characteristic is WRITE_ENC, so
// creds only cross an ENCRYPTED (Just Works bonded) link — not MITM-authenticated until
// QR/OOB pairing lands. The store keeps them in RAM only, never flashed.
class NetTgtCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c) override {
    std::string v = c->getValue();
    if (v.empty()) { netscan_target_clear(); return; }
    size_t i = 0;
    uint8_t slen = (uint8_t)v[i++];
    if (slen == 0 || slen > 32 || i + slen > v.size()) { netscan_target_clear(); return; }
    char ssid[33] = {}; memcpy(ssid, v.data() + i, slen); i += slen;
    char pass[64] = {};
    if (i < v.size()) {
      uint8_t plen = (uint8_t)v[i++];
      if (plen > 63 || i + plen > v.size()) { ESP_LOGW(TAG, "bad netscan target frame"); return; }
      memcpy(pass, v.data() + i, plen);
    }
    netscan_target_set(ssid, pass);
    ESP_LOGI(TAG, "netscan target set: '%s' (%s)", ssid, pass[0] ? "wpa2" : "open");
  }
};

static bool ble_init(void) {
  s_sub = bus_subscribe(TOPIC_OBSERVATION | TOPIC_VPET | TOPIC_STATUS, 64);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }

  // Late-connect replay cache (PSRAM). Degrade gracefully: if the alloc fails the bridge still
  // streams live observations, phones just miss whatever was discovered before they connected.
  s_cache = (cache_ent_t*)heap_caps_calloc(CACHE_CAP, sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_cache) ESP_LOGW(TAG, "replay cache alloc failed — late-connect replay disabled");

  if (!NimBLEDevice::getInitialized()) NimBLEDevice::init("BEE");  // shared controller (also ble_scan)
  NimBLEDevice::setMTU(BLE_MTU);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);

  // Link security: LE Secure Connections + bonding, so the control surface (all writes,
  // incl. the WiFi passphrase on NetscanTarget) rides an ENCRYPTED link — a passive sniffer
  // can no longer read creds off the air. The Xiao has no display/keypad (IO = NoInputNoOutput),
  // so pairing is "Just Works": encrypted via ECDH, but NOT MITM-authenticated at first pairing.
  // Closing MITM needs an out-of-band channel (QR/passkey) — the tracked follow-up. Bonds
  // persist in NVS, so a returning Queen reconnects without re-pairing. Notifications
  // (ScanStream/Status/telemetry) stay open so any phone can still watch the swarm.
  NimBLEDevice::setSecurityAuth(true, false, true);         // bonding, no-MITM, secure-connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  s_server = NimBLEDevice::createServer();
  s_server->setCallbacks(new SrvCb());

  // WRITE_ENC on every control write: NimBLE refuses the write (and triggers pairing) until
  // the link is encrypted, so commands/config/creds never cross a plaintext link. READs and
  // NOTIFYs are left open by design (the swarm view is public; only control is gated).
  NimBLEService* ctl = s_server->createService(UUID_SVC_CONTROL);
  ctl->createCharacteristic(UUID_CHR_COMMAND, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC)->setCallbacks(new CmdCb());
  ctl->createCharacteristic(UUID_CHR_CONFIG, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC)->setCallbacks(new CfgCb());
  ctl->createCharacteristic(UUID_CHR_NETSCAN_TGT, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC)->setCallbacks(new NetTgtCb());
  s_status = ctl->createCharacteristic(UUID_CHR_STATUS, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  s_netscan_stat = ctl->createCharacteristic(UUID_CHR_NETSCAN_STAT, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  ctl->start();

  NimBLEService* sd = s_server->createService(UUID_SVC_SCANDATA);
  s_scanstream = sd->createCharacteristic(UUID_CHR_SCANSTREAM, NIMBLE_PROPERTY::NOTIFY);
  s_scanstream->setCallbacks(new ScanStreamCb());   // fire the replay only once the phone subscribes
  sd->createCharacteristic(UUID_CHR_SCANCTRL, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC)->setCallbacks(new ScanCtlCb());
  sd->start();

  NimBLEService* tel = s_server->createService(UUID_SVC_TELEMETRY);
  s_battery = tel->createCharacteristic(NimBLEUUID((uint16_t)0x2A19), NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  s_metrics = tel->createCharacteristic(UUID_CHR_METRICS, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  tel->start();

  NimBLEService* vp = s_server->createService(UUID_SVC_VPET);
  s_vpet_stats = vp->createCharacteristic(UUID_CHR_VPET_STATS, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  vp->createCharacteristic(UUID_CHR_VPET_INT, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC)->setCallbacks(new IntCb());
  vp->start();

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->addServiceUUID(UUID_SVC_CONTROL);
  adv->addServiceUUID(UUID_SVC_SCANDATA);
  // Advertise a per-unit identity: "BEE-XXXXXX" from the last 3 bytes of the BT MAC
  // (= the BLE advertising address the phone sees as remoteId). Deterministic, no
  // storage — this is stable hardware identity; the phone layers a nickname on top.
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_BT);
  char name[16];
  snprintf(name, sizeof name, "BEE-%02X%02X%02X", mac[3], mac[4], mac[5]);
  adv->setName(name);
  ESP_LOGI(TAG, "advertising as %s", name);
  return true;
}

static void ble_start(void) {
  NimBLEDevice::startAdvertising();
  xTaskCreatePinnedToCore(ble_task, "ble_bridge", 8192, NULL, 5, &s_task, 1);
  ESP_LOGI(TAG, "advertising as BEE");
}

static void ble_stop(void) {
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
  NimBLEDevice::stopAdvertising();
}

extern const bee_module_t mod_ble_bridge;
const bee_module_t mod_ble_bridge = {
  "ble_bridge",
  CAP_RADIO_BLE,
  ble_init, ble_start, ble_stop, nullptr, nullptr,
};
