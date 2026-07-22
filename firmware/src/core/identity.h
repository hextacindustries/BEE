// core/identity.h — this BEE's long-term messaging identity + friend store (ARCHITECTURE §5.4,
// MVP #8). A per-BEE X25519 keypair (generated once on first boot, persisted to NVS) is the
// addressable identity for directed encrypted messaging; the node_id equals the gossip origin_id
// (STA-MAC low 16 bits) so messaging and mesh attribution share one address space. "Friends" are
// peer BEEs whose public keys we've learned via QR pairing; a directed-message key to a friend is
// X25519(my_priv, friend_pub) → KDF (see proto/crypto). NVS-backed, not a bus/radio module.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "proto/crypto.h"

#define IDENTITY_FRIEND_MAX 32   // capped so the NVS blob + RAM table stay bounded

// Load the keypair + friend table from NVS, generating a fresh keypair on first boot. Must run
// after config_init() (which brings up nvs_flash). Returns false if the keypair is unavailable
// (NVS failure / keygen failure) — messaging then stays disabled, the rest of the BEE runs.
bool identity_init(void);
bool identity_ready(void);

uint16_t identity_node_id(void);            // == gossip origin_id (STA MAC low 16 bits)
const uint8_t* identity_pubkey(void);       // this BEE's X25519 public key (32 B, little-endian)

// Friend store: peer node_id → X25519 public key. add is idempotent (updates the key if the id is
// already known) and persists to NVS. Returns false only on a full table / NVS write failure.
bool identity_add_friend(uint16_t id, const uint8_t pub[CRYPTO_X25519_LEN]);
// Forget a friend (unpair): drop its key from the table + NVS so the slot is reclaimed and the
// BEE can no longer derive a DM key to it. Returns false if the id isn't a friend or the NVS
// write fails. Idempotent from the caller's view (removing an unknown id is a no-op → false).
bool identity_remove_friend(uint16_t id);
bool identity_friend_pubkey(uint16_t id, uint8_t out_pub[CRYPTO_X25519_LEN]);
uint8_t identity_friend_count(void);

// Derive the AES-256 directed-message key for a known friend. False if the peer isn't a friend
// (pair first) or the curve/KDF fails.
bool identity_dm_key(uint16_t peer_id, uint8_t out_key[CRYPTO_DM_KEY_LEN]);
