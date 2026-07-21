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

// ---- Directed-message crypto (ARCHITECTURE §5.4, MVP #8) --------------------
// Per-pair end-to-end encryption layered INSIDE the swarm-key gossip envelope, so directed
// messages route across the mesh (swarm members relay blind) but only the addressed BEE reads
// the content. Identity = a long-term X25519 keypair per BEE (core/identity). A message key is
// X25519(my_priv, peer_pub) → HMAC-SHA256 KDF → AES-256-GCM. The shared secret is symmetric, so
// both ends derive the same key; a valid GCM tag implicitly authenticates the sender (only the
// two key-holders can derive it). No forward secrecy (static keys) — MVP call, §5.4.
#define CRYPTO_X25519_LEN  32   // raw X25519 public / private key (little-endian)
#define CRYPTO_DM_KEY_LEN  32   // derived AES-256 message key

// Fill out[0..len) with hardware-RNG bytes (nonces, key material). Always available.
void crypto_random(uint8_t* out, uint32_t len);

// Generate a fresh X25519 identity keypair. Returns false on RNG/curve failure.
bool crypto_dm_keygen(uint8_t priv[CRYPTO_X25519_LEN], uint8_t pub[CRYPTO_X25519_LEN]);

// Derive the shared AES-256 message key for a peer: X25519(my_priv, peer_pub) → KDF. Symmetric
// (peer derives the identical key from their side). Returns false on curve/KDF failure.
bool crypto_dm_derive(const uint8_t my_priv[CRYPTO_X25519_LEN],
                      const uint8_t peer_pub[CRYPTO_X25519_LEN],
                      uint8_t out_key[CRYPTO_DM_KEY_LEN]);

// AES-256-GCM seal/open under a derived message key (a fresh GCM context per call, since the
// key is per-peer). Same AAD/nonce/tag contract as crypto_seal/open. Caller supplies a unique
// nonce per (key, message).
bool crypto_dm_seal(const uint8_t key[CRYPTO_DM_KEY_LEN], const uint8_t* aad, uint16_t aad_len,
                    uint8_t* payload, uint16_t len,
                    const uint8_t nonce[CRYPTO_NONCE_LEN], uint8_t tag[CRYPTO_TAG_LEN]);
bool crypto_dm_open(const uint8_t key[CRYPTO_DM_KEY_LEN], const uint8_t* aad, uint16_t aad_len,
                    uint8_t* payload, uint16_t len,
                    const uint8_t nonce[CRYPTO_NONCE_LEN], const uint8_t tag[CRYPTO_TAG_LEN]);

// End-to-end self-test: keygen two identities, cross-derive, assert keys match, round-trip a
// sealed message. Returns true on full success. For on-hardware bring-up (bench), not shipped.
bool crypto_dm_selftest(void);
