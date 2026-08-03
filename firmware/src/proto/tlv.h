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
  TLV_AP   = 0x01,  // mac[6] rssi ch flags ssid_len ssid[..] age_s(u16) active(u8)
  TLV_STA  = 0x02,  // mac[6] rssi(i8) ch(u8)
  TLV_BLE  = 0x03,  // mac[6] rssi appearance(u16) name_len name[..] age_s(u16) active(u8)
  TLV_PORT = 0x04,  // mac[6] port(u16) proto(u8)
  TLV_CSI  = 0x05,  // mac[6] doppler_cq(i16)
  TLV_ANOM = 0x06,  // mac[6] flags(u16) ch(u8) rssi(i8) subtype(u8) sources(u8)
                    //   flags = flood intensity (frames in window); subtype = anom_subtype_t;
                    //   sources = distinct spoofed transmitter MACs seen (attack fingerprint).
                    //   Legacy 8-byte form (mac+flags only) still decodes — extra bytes optional.
  TLV_SHADOW = 0x07, // mac[6] rssi(i8) tier(u8) windows(u8) locations(u8) score(u8) first_ms(u32 LE)
                     //   persistence-engine hit (OBS_SHADOW); tier = persist_tier_t, score 0..255.
  TLV_MOOD = 0x10,  // mood(u8) forage(u8) alert(u8) bond(u8) reson(u8) stasis(u8)
  TLV_STAT = 0x11,  // reserved (stats currently fold into TLV_MOOD)
  TLV_ORIGIN = 0x20,  // origin_id(u16) — attribution marker: records that follow in this
                      //   scan-stream area belong to this origin until the next marker.
                      //   Absent = origin 0 (this BEE). A decoder that ignores 0x20 still
                      //   parses (forward-compatible). ble_bridge-only today; harmless on mesh.
  TLV_NAME = 0x21,    // node_id(u16) name_len(u8) name[..≤20] — swarm-visible operator name.
                      //   Rides gossip so a claimed BEE's friendly name reaches every peer
                      //   and every connected phone. name_len clamped to 20 on encode/decode.
} tlv_type_t;

// Append one observation as a TLV record at buf (cap = bytes free there). Returns
// bytes written, or 0 if it would not fit (caller flushes its chunk and retries).
// now_ms: current time for TLV_AP/TLV_BLE age_s/active trailing fields (ts_ms is the
// observation's own timestamp). now_ms==0 is a sentinel meaning "no clock available"
// -> encodes age_s=0, active=1 (gossip's internal re-encode path uses this).
uint16_t tlv_encode_obs(const bee_observation_t* o, uint8_t* buf, uint16_t cap,
                        uint32_t now_ms);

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

// Attribution marker (TLV_ORIGIN): emit into the scan-stream area when the origin of the
// records being forwarded changes. value = origin_id(u16, little-endian). Returns bytes
// written, or 0 if it would not fit (caller flushes + retries, same contract as _obs).
uint16_t tlv_encode_origin(uint16_t origin_id, uint8_t* buf, uint16_t cap);

// Swarm operator name (TLV_NAME): value = node_id(u16 LE) name_len(u8) name[name_len].
// name is clamped to 20 bytes on encode. Returns bytes written, or 0 if it would not fit
// (same flush-and-retry contract as _obs). Decode is the inverse: fills *node_id and a
// NUL-terminated name[21] (≤20 bytes), returns bytes consumed (0 = truncated/garbage → stop),
// *produced true only when a well-formed name was read (framed-but-short → consumed, skipped).
uint16_t tlv_encode_name(uint16_t node_id, const char* name, uint8_t* buf, uint16_t cap);
uint16_t tlv_decode_name(const uint8_t* buf, uint16_t avail, uint16_t* node_id,
                         char name[21], bool* produced);
