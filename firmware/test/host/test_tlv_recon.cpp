#include "proto/tlv.h"
#include <cassert>
#include <cstring>
#include <cstdio>

static void test_ap_age_active() {
  bee_observation_t o; memset(&o, 0, sizeof(o));
  o.kind = OBS_WIFI_AP; o.rssi = -40; o.channel = 6; o.flags = OBSF_ENCRYPTED;
  strcpy(o.wifi_ap.ssid, "netgear"); o.ts_ms = 1000;
  uint8_t buf[64];
  uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf), /*now_ms=*/61000); // 60 s old
  assert(n > 0);
  // len byte = 6+1+1+1+1+7 (ssid) + 2 (age) + 1 (active) = 20
  assert(buf[0] == TLV_AP && buf[1] == 20);
  const uint8_t* v = buf + 2;
  uint16_t age = v[17] | (v[18] << 8);
  assert(age == 60);
  assert(v[19] == 1); // 60 s < ACTIVE_TTL_S (90) → active
}

static void test_ble_name_and_active() {
  bee_observation_t o; memset(&o, 0, sizeof(o));
  o.kind = OBS_BLE_DEV; o.rssi = -55; o.ble.appearance = 0x0241;
  strcpy(o.ble.name, "HC-05"); o.ts_ms = 5000;
  uint8_t buf[64];
  uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf), /*now_ms=*/5000); // age 0 → active
  assert(buf[0] == TLV_BLE);
  const uint8_t* v = buf + 2;
  assert(v[9] == 5);                       // name_len
  assert(memcmp(v + 10, "HC-05", 5) == 0);
  uint16_t age = v[15] | (v[16] << 8);
  assert(age == 0 && v[17] == 1);          // active
  bee_observation_t r; bool produced;
  uint16_t c = tlv_decode_obs(buf, n, &r, &produced);
  assert(produced && c == n && r.kind == OBS_BLE_DEV && r.rssi == -55);
}

static void test_now0_sentinel() {
  bee_observation_t o; memset(&o, 0, sizeof(o));
  o.kind = OBS_WIFI_AP; o.ts_ms = 1000;
  uint8_t buf[64];
  uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf), /*now_ms=*/0);
  const uint8_t* v = buf + 2;
  // ssid_len 0 → age at v[6+1+1+1+1]=v[10]
  uint16_t age = v[10] | (v[11] << 8);
  assert(age == 0 && v[12] == 1);
  (void)n;
}

int main() {
  test_ap_age_active(); test_ble_name_and_active(); test_now0_sentinel();
  printf("test_tlv_recon OK\n"); return 0;
}
