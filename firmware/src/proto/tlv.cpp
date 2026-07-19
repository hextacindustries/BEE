#include "proto/tlv.h"
#include <string.h>

static uint16_t put(uint8_t* b, uint16_t cap, uint8_t type, const uint8_t* val, uint8_t len) {
  uint16_t need = 2 + len;
  if (need > cap) return 0;
  b[0] = type;
  b[1] = len;
  memcpy(b + 2, val, len);
  return need;
}

uint16_t tlv_encode_obs(const bee_observation_t* o, uint8_t* buf, uint16_t cap) {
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
      return put(buf, cap, TLV_AP, v, n);
    }
    case OBS_WIFI_STA:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->channel;
      return put(buf, cap, TLV_STA, v, n);
    case OBS_BLE_DEV:
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->ble.appearance & 0xFF;
      v[n++] = o->ble.appearance >> 8;
      return put(buf, cap, TLV_BLE, v, n);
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
      return put(buf, cap, TLV_ANOM, v, n);
  }
  return 0;
}
