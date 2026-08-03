#include "proto/tlv.h"
#include <string.h>

static inline uint16_t rd16(const uint8_t* p) { return p[0] | (p[1] << 8); }

static uint16_t put(uint8_t* b, uint16_t cap, uint8_t type, const uint8_t* val, uint8_t len) {
  uint16_t need = 2 + len;
  if (need > cap) return 0;
  b[0] = type;
  b[1] = len;
  memcpy(b + 2, val, len);
  return need;
}

#define ACTIVE_TTL_S 90
// Appends age_s(u16 LE) + active(u8) at v[n..]. now_ms==0 is the "no clock" sentinel:
// age_s=0, active=1 (see tlv.h doc on tlv_encode_obs).
static uint8_t put_age(uint8_t* v, uint8_t n, uint32_t ts_ms, uint32_t now_ms) {
  uint32_t age = 0;
  if (now_ms != 0 && now_ms >= ts_ms) age = (now_ms - ts_ms) / 1000;
  if (age > 65535u) age = 65535u;
  uint8_t active = (now_ms == 0) ? 1 : (age < ACTIVE_TTL_S ? 1 : 0);
  v[n++] = (uint8_t)(age & 0xFF);
  v[n++] = (uint8_t)(age >> 8);
  v[n++] = active;
  return n;
}

uint16_t tlv_encode_obs(const bee_observation_t* o, uint8_t* buf, uint16_t cap,
                        uint32_t now_ms) {
  uint8_t v[48];
  uint8_t n = 0;
  switch (o->kind) {
    case OBS_WIFI_AP: {
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->channel;
      v[n++] = (uint8_t)(o->flags & 0xFF);
      uint8_t sl = (uint8_t)strnlen(o->wifi_ap.ssid, 32);
      v[n++] = sl;
      memcpy(v + n, o->wifi_ap.ssid, sl); n += sl;
      n = put_age(v, n, o->ts_ms, now_ms);
      return put(buf, cap, TLV_AP, v, n);
    }
    case OBS_WIFI_STA:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->channel;
      return put(buf, cap, TLV_STA, v, n);
    case OBS_BLE_DEV: {
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->ble.appearance & 0xFF;
      v[n++] = o->ble.appearance >> 8;
      uint8_t nl = (uint8_t)strnlen(o->ble.name, 29);
      v[n++] = nl; memcpy(v + n, o->ble.name, nl); n += nl;
      n = put_age(v, n, o->ts_ms, now_ms);
      return put(buf, cap, TLV_BLE, v, n);
    }
    case OBS_PORT:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = o->port.port & 0xFF;
      v[n++] = o->port.port >> 8;
      v[n++] = o->port.proto;
      return put(buf, cap, TLV_PORT, v, n);
    case OBS_CSI_EVENT:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = o->csi.doppler_cq & 0xFF;
      v[n++] = (o->csi.doppler_cq >> 8) & 0xFF;
      return put(buf, cap, TLV_CSI, v, n);
    case OBS_ANOMALY:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = o->flags & 0xFF;
      v[n++] = o->flags >> 8;
      v[n++] = o->channel;                 // attack fingerprint (see tlv.h TLV_ANOM)
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->anom.subtype;
      v[n++] = o->anom.sources;
      return put(buf, cap, TLV_ANOM, v, n);
    case OBS_SHADOW:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->shadow.tier;
      v[n++] = o->shadow.windows;
      v[n++] = o->shadow.locations;
      v[n++] = o->shadow.score;
      v[n++] = o->shadow.first_ms & 0xFF;          // first_ms u32, little-endian
      v[n++] = (o->shadow.first_ms >> 8) & 0xFF;
      v[n++] = (o->shadow.first_ms >> 16) & 0xFF;
      v[n++] = (o->shadow.first_ms >> 24) & 0xFF;
      return put(buf, cap, TLV_SHADOW, v, n);
  }
  return 0;
}

uint16_t tlv_decode_obs(const uint8_t* buf, uint16_t avail, bee_observation_t* o,
                        bool* produced) {
  *produced = false;
  if (avail < 2) return 0;
  uint8_t type = buf[0], len = buf[1];
  if ((uint16_t)2 + len > avail) return 0;              // truncated → stop the parse
  const uint8_t* v = buf + 2;
  memset(o, 0, sizeof(*o));
  switch (type) {
    case TLV_AP: {
      if (len < 10) return 2 + len;                     // malformed-but-framed → skip
      o->kind = OBS_WIFI_AP;
      memcpy(o->mac, v, 6);
      o->rssi = (int8_t)v[6]; o->channel = v[7]; o->flags = v[8];
      uint8_t sl = v[9]; if (sl > 32) sl = 32;
      if ((uint16_t)10 + sl > len) return 2 + len;
      memcpy(o->wifi_ap.ssid, v + 10, sl); o->wifi_ap.ssid[sl] = 0;
      break;
    }
    case TLV_STA:
      if (len < 8) return 2 + len;
      o->kind = OBS_WIFI_STA;
      memcpy(o->mac, v, 6); o->rssi = (int8_t)v[6]; o->channel = v[7];
      break;
    case TLV_BLE:
      if (len < 9) return 2 + len;
      o->kind = OBS_BLE_DEV;
      memcpy(o->mac, v, 6); o->rssi = (int8_t)v[6]; o->ble.appearance = rd16(v + 7);
      break;
    case TLV_PORT:
      if (len < 9) return 2 + len;
      o->kind = OBS_PORT;
      memcpy(o->mac, v, 6); o->port.port = rd16(v + 6); o->port.proto = v[8];
      break;
    case TLV_CSI:
      if (len < 8) return 2 + len;
      o->kind = OBS_CSI_EVENT;
      memcpy(o->mac, v, 6); o->csi.doppler_cq = (int16_t)rd16(v + 6);
      break;
    case TLV_ANOM:
      if (len < 8) return 2 + len;
      o->kind = OBS_ANOMALY;
      memcpy(o->mac, v, 6); o->flags = rd16(v + 6);
      if (len >= 12) {                      // extended fingerprint (legacy 8-byte form omits it)
        o->channel = v[8];
        o->rssi = (int8_t)v[9];
        o->anom.subtype = v[10];
        o->anom.sources = v[11];
      }
      break;
    case TLV_SHADOW:
      if (len < 15) return 2 + len;
      o->kind = OBS_SHADOW;
      memcpy(o->mac, v, 6);
      o->rssi = (int8_t)v[6];
      o->shadow.tier = v[7];
      o->shadow.windows = v[8];
      o->shadow.locations = v[9];
      o->shadow.score = v[10];
      o->shadow.first_ms = (uint32_t)v[11] | ((uint32_t)v[12] << 8) |
                           ((uint32_t)v[13] << 16) | ((uint32_t)v[14] << 24);
      break;
    default:
      return 2 + len;                                   // MOOD/STAT/unknown → skip cleanly
  }
  *produced = true;
  return 2 + len;
}

uint16_t tlv_encode_vpet(const vpet_evt_t* v, uint8_t* buf, uint16_t cap) {
  uint8_t val[6] = { v->mood, v->forage, v->alertness, v->bond, v->resonance, v->stasis };
  return put(buf, cap, TLV_MOOD, val, sizeof(val));
}

uint16_t tlv_encode_origin(uint16_t origin_id, uint8_t* buf, uint16_t cap) {
  uint8_t val[2] = { (uint8_t)(origin_id & 0xFF), (uint8_t)(origin_id >> 8) };
  return put(buf, cap, TLV_ORIGIN, val, sizeof(val));
}

uint16_t tlv_encode_name(uint16_t node_id, const char* name, uint8_t* buf, uint16_t cap) {
  uint8_t nl = (uint8_t)strnlen(name, 20);
  uint8_t val[23];                                   // node(2) + name_len(1) + name(≤20)
  val[0] = (uint8_t)(node_id & 0xFF);
  val[1] = (uint8_t)(node_id >> 8);
  val[2] = nl;
  memcpy(val + 3, name, nl);
  return put(buf, cap, TLV_NAME, val, (uint8_t)(3 + nl));
}

uint16_t tlv_decode_name(const uint8_t* buf, uint16_t avail, uint16_t* node_id,
                         char name[21], bool* produced) {
  *produced = false;
  if (avail < 2) return 0;
  uint8_t type = buf[0], len = buf[1];
  if ((uint16_t)2 + len > avail) return 0;           // truncated → stop the parse
  if (type != TLV_NAME || len < 3) return 2 + len;   // not a name / no room for header → skip
  const uint8_t* v = buf + 2;
  uint8_t nl = v[2]; if (nl > 20) nl = 20;
  if ((uint16_t)3 + nl > len) return 2 + len;        // framed-but-short → skip cleanly
  *node_id = rd16(v);
  memcpy(name, v + 3, nl);
  name[nl] = 0;
  *produced = true;
  return 2 + len;
}

uint16_t tlv_decode_vpet(const uint8_t* buf, uint16_t avail, vpet_evt_t* v, bool* produced) {
  *produced = false;
  if (avail < 2) return 0;
  uint8_t type = buf[0], len = buf[1];
  if ((uint16_t)2 + len > avail) return 0;              // truncated → stop the parse
  if (type != TLV_MOOD || len < 6) return 2 + len;      // not a mood record → skip cleanly
  const uint8_t* x = buf + 2;
  v->mood = x[0]; v->forage = x[1]; v->alertness = x[2];
  v->bond = x[3]; v->resonance = x[4]; v->stasis = x[5];
  *produced = true;
  return 2 + len;
}
