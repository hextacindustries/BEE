// proto/crypto.h — swarm-key AEAD (AES-128-GCM) for the mesh (ARCHITECTURE §5.2).
// A shared codec like proto/tlv, NOT a bus/radio module: gossip calls seal() before TX
// and open() after RX. Holds one 128-bit swarm key (MVP: a baked dev key so a freshly
// flashed swarm interoperates at hand-out; §5.1 QR/NVS provisioning replaces it later).
// AES is hardware-accelerated on the ESP32-S3, driving mbedTLS' GCM core.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define CRYPTO_NONCE_LEN 12
#define CRYPTO_TAG_LEN   16
#define CRYPTO_OVERHEAD  (CRYPTO_NONCE_LEN + CRYPTO_TAG_LEN)   // 28 B on the wire

bool crypto_init(void);        // load swarm key + init GCM ctx; false if unavailable
bool crypto_available(void);

// Encrypt payload[0..len) in place under the swarm key. `aad` (the immutable frame
// header) is authenticated but not encrypted; the caller supplies a nonce that is unique
// per key (never reused). Writes the 16-byte tag. Returns true on success.
bool crypto_seal(const uint8_t* aad, uint16_t aad_len,
                 uint8_t* payload, uint16_t len,
                 const uint8_t nonce[CRYPTO_NONCE_LEN], uint8_t tag[CRYPTO_TAG_LEN]);

// Inverse. Returns true only if the tag verifies (tamper / wrong key / replayed-and-
// mutated → false; payload is then indeterminate and the caller drops the frame).
bool crypto_open(const uint8_t* aad, uint16_t aad_len,
                 uint8_t* payload, uint16_t len,
                 const uint8_t nonce[CRYPTO_NONCE_LEN], const uint8_t tag[CRYPTO_TAG_LEN]);
