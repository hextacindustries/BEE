// proto/tlv.h — the ONE serialization vocabulary shared by ble_bridge (phone link)
// and gossip (ESP-NOW/LoRa mesh). ARCHITECTURE §4.2 + §7.2: "one serializer reused"
// so a new record type is a single edit and both transports carry it. A record is
// type(1) len(1) value(len), values little-endian.
//
// THIS FILE IS AUTHORITATIVE for the record layout: the Flutter Queen and every peer
// BEE must decode it byte-for-byte. Do not vary the encoding per transport.
#pragma once
#include <stdint.h>
#include "core/evt.h"

// Record types mirror obs_kind_t (§2.1) plus vpet MOOD/STAT (wired in step 4).
typedef enum : uint8_t {
  TLV_AP   = 0x01,  // mac[6] rssi(i8) ch(u8) flags(u8) ssid_len(u8) ssid[ssid_len]
  TLV_STA  = 0x02,  // mac[6] rssi(i8) ch(u8)
  TLV_BLE  = 0x03,  // mac[6] rssi(i8) appearance(u16)
  TLV_PORT = 0x04,  // mac[6] port(u16) proto(u8)
  TLV_CSI  = 0x05,  // mac[6] doppler_cq(i16)
  TLV_ANOM = 0x06,  // mac[6] flags(u16)
  TLV_MOOD = 0x10,  // mood(u8) alert(u8) threat(u8) courage(u8) reson(u8) stasis(u8)
  TLV_STAT = 0x11,  // reserved (stats currently fold into TLV_MOOD)
} tlv_type_t;

// Append one observation as a TLV record at buf (cap = bytes free there). Returns
// bytes written, or 0 if it would not fit (caller flushes its chunk and retries).
uint16_t tlv_encode_obs(const bee_observation_t* o, uint8_t* buf, uint16_t cap);

// Decode one TLV record at buf (avail bytes there) — the inverse used by gossip on RX.
// Returns bytes consumed so the caller can advance its cursor; 0 means truncated/garbage
// (stop). *produced is true when o was filled with a publishable observation, false for
// records that don't map to one yet (MOOD/STAT, unknown types) — still consumed, skip.
uint16_t tlv_decode_obs(const uint8_t* buf, uint16_t avail, bee_observation_t* o,
                        bool* produced);

// VPet mood/stats as a TLV_MOOD record — carried by gossip so moods spread across the
// swarm (mood contagion) and reflected to the phone. Same little-endian record shape.
// The RX caller dispatches on the type byte (TLV_MOOD) and routes here instead of
// tlv_decode_obs. *produced true when v was filled.
uint16_t tlv_encode_vpet(const vpet_evt_t* v, uint8_t* buf, uint16_t cap);
uint16_t tlv_decode_vpet(const uint8_t* buf, uint16_t avail, vpet_evt_t* v, bool* produced);
