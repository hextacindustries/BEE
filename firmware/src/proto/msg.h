// proto/msg.h — directed 1:1 messaging wire layout (MVP #8, phase M1). AUTHORITATIVE for the
// on-mesh directed-message frame; the Flutter Queen mirrors only the BLE-facing chars (it never
// parses this mesh frame). ARCHITECTURE §5.4 (identity) + §4 (gossip envelope).
//
// A directed message is a gossip frame with msg_type == MT_MSG (0x04), the slot PROTOCOL.md
// reserved for "encrypted message". It is DOUBLE-SEALED:
//   inner  AES-256-GCM under the pairwise DM key  (X25519(my_priv, peer_pub) → HMAC-SHA256 KDF,
//          see proto/crypto crypto_dm_*) — only the addressed recipient can open it;
//   outer  the normal gossip AES-128-GCM swarm seal over the whole payload — so every swarm
//          member relays it blind (dedup/TTL as usual) but cannot read it.
// This struct is the INNER, swarm-decrypted payload that rides in the gossip frame body:
//
//   off  size  field
//   0    2     dest_id   (u16 LE)  recipient node_id (== gossip origin_id / STA-MAC low 16 bits)
//   2    2     src_id    (u16 LE)  sender node_id (reply address + selects the KDF peer key)
//   4    2     msg_id    (u16 LE)  per-sender message counter (display/dedup; NOT the gossip seq)
//   6    12    nonce               AES-256-GCM nonce for the inner DM seal
//   18   1     ct_len    (u8)      inner ciphertext length (== plaintext length, ≤ MSG_TEXT_MAX)
//   19   ct_len ct                 inner AES-256-GCM ciphertext of the UTF-8 message
//   19+ct_len 16 tag               inner AES-256-GCM auth tag
//
// Budget: fixed overhead MSG_FRAME_HDR(19)+MSG_TAG_LEN(16)=35 B. With the gossip payload cap
// TX_PAYLOAD_MAX=200, ciphertext ≤ 165; we cap plaintext at MSG_TEXT_MAX=160 for margin. On the
// wire the outer gossip frame then adds its 9-byte header + 28-byte swarm nonce/tag (≤250 MTU).
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define MT_MSG          0x04    // gossip frame msg_type for a directed message (PROTOCOL.md §0x04)
#define MSG_NONCE_LEN   12
#define MSG_TAG_LEN     16
#define MSG_TEXT_MAX    160     // max plaintext bytes (UTF-8); keeps a sealed frame ≤ gossip budget
#define MSG_FRAME_HDR   19      // dest+src+msg_id+nonce+ct_len, before the ciphertext
#define MSG_FRAME_MAX   (MSG_FRAME_HDR + MSG_TEXT_MAX + MSG_TAG_LEN)   // 195

// Pack a sealed directed message into buf. `ct`/`ct_len` are the inner AES-256-GCM ciphertext
// (ct_len == plaintext length, ≤ MSG_TEXT_MAX). Returns bytes written, or 0 if ct_len is out of
// range or the frame would not fit `cap`.
uint16_t msg_frame_pack(uint16_t dest, uint16_t src, uint16_t msg_id,
                        const uint8_t nonce[MSG_NONCE_LEN],
                        const uint8_t* ct, uint8_t ct_len,
                        const uint8_t tag[MSG_TAG_LEN],
                        uint8_t* buf, uint16_t cap);

// Unpack a sealed directed message. On success fills the scalar out-params + `nonce`/`tag`, points
// `*ct` into `buf` (no copy) with `*ct_len`, and returns true. Returns false on a truncated or
// overlong frame. Does NOT decrypt — the caller opens the inner seal via crypto_dm_open once it
// has the peer's DM key (identity_dm_key).
bool msg_frame_unpack(const uint8_t* buf, uint16_t len,
                      uint16_t* dest, uint16_t* src, uint16_t* msg_id,
                      uint8_t nonce[MSG_NONCE_LEN],
                      const uint8_t** ct, uint8_t* ct_len,
                      uint8_t tag[MSG_TAG_LEN]);
