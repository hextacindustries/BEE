#include "core/identity.h"
#include "proto/crypto.h"
#include "nvs.h"
#include "esp_mac.h"
#include "esp_log.h"
#include <string.h>

static const char* TAG = "identity";
static const char* NS  = "bee_id";   // NVS namespace (separate from config's "bee")

// NVS keys (<=15 chars): private key, public key, friend blob.
static const char* K_SK = "sk";
static const char* K_PK = "pk";
static const char* K_FR = "friends";

typedef struct __attribute__((packed)) {
  uint16_t id;
  uint8_t  pub[CRYPTO_X25519_LEN];
} friend_ent_t;

static uint8_t       s_priv[CRYPTO_X25519_LEN];
static uint8_t       s_pub[CRYPTO_X25519_LEN];
static uint16_t      s_node_id;
static friend_ent_t  s_friends[IDENTITY_FRIEND_MAX];
static uint8_t       s_friend_count;
static bool          s_ready;

// Load the 32-byte keypair, or generate + persist it on first boot. Returns false on failure.
static bool load_or_make_keypair(void) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) { ESP_LOGE(TAG, "nvs_open failed"); return false; }

  size_t sk_len = sizeof(s_priv), pk_len = sizeof(s_pub);
  esp_err_t esk = nvs_get_blob(h, K_SK, s_priv, &sk_len);
  esp_err_t epk = nvs_get_blob(h, K_PK, s_pub, &pk_len);
  if (esk == ESP_OK && epk == ESP_OK && sk_len == sizeof(s_priv) && pk_len == sizeof(s_pub)) {
    nvs_close(h);
    ESP_LOGI(TAG, "identity loaded from NVS");
    return true;
  }

  // First boot (or corrupt/short blob): mint a fresh keypair and persist it.
  if (!crypto_dm_keygen(s_priv, s_pub)) { nvs_close(h); return false; }
  bool ok = nvs_set_blob(h, K_SK, s_priv, sizeof(s_priv)) == ESP_OK &&
            nvs_set_blob(h, K_PK, s_pub, sizeof(s_pub)) == ESP_OK &&
            nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (!ok) { ESP_LOGE(TAG, "keypair persist failed"); return false; }
  ESP_LOGI(TAG, "generated new identity keypair");
  return true;
}

static void load_friends(void) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;   // none yet
  size_t len = sizeof(s_friends);
  if (nvs_get_blob(h, K_FR, s_friends, &len) == ESP_OK && (len % sizeof(friend_ent_t)) == 0) {
    s_friend_count = (uint8_t)(len / sizeof(friend_ent_t));
  }
  nvs_close(h);
}

static bool persist_friends(void) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
  bool ok = nvs_set_blob(h, K_FR, s_friends, s_friend_count * sizeof(friend_ent_t)) == ESP_OK &&
            nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return ok;
}

bool identity_init(void) {
  if (s_ready) return true;

  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);      // efuse base MAC — no wifi-start dependency
  s_node_id = (uint16_t)((mac[4] << 8) | mac[5]);   // matches gossip's origin_id derivation

  if (!load_or_make_keypair()) return false;
  load_friends();
  s_ready = true;
  ESP_LOGI(TAG, "node 0x%04X ready, %u friend(s)", s_node_id, s_friend_count);
  return true;
}

bool identity_ready(void) { return s_ready; }
uint16_t identity_node_id(void) { return s_node_id; }
const uint8_t* identity_pubkey(void) { return s_pub; }
uint8_t identity_friend_count(void) { return s_friend_count; }

static friend_ent_t* find_friend(uint16_t id) {
  for (uint8_t i = 0; i < s_friend_count; i++)
    if (s_friends[i].id == id) return &s_friends[i];
  return nullptr;
}

bool identity_add_friend(uint16_t id, const uint8_t pub[CRYPTO_X25519_LEN]) {
  if (id == s_node_id) return false;                 // don't friend yourself
  friend_ent_t* f = find_friend(id);
  if (!f) {
    if (s_friend_count >= IDENTITY_FRIEND_MAX) { ESP_LOGW(TAG, "friend table full"); return false; }
    f = &s_friends[s_friend_count++];
    f->id = id;
  }
  memcpy(f->pub, pub, CRYPTO_X25519_LEN);            // add or update the key
  if (!persist_friends()) { ESP_LOGE(TAG, "friend persist failed"); return false; }
  ESP_LOGI(TAG, "paired friend 0x%04X (%u total)", id, s_friend_count);
  return true;
}

bool identity_remove_friend(uint16_t id) {
  for (uint8_t i = 0; i < s_friend_count; i++) {
    if (s_friends[i].id != id) continue;
    for (uint8_t j = i; j + 1 < s_friend_count; j++) s_friends[j] = s_friends[j + 1]; // compact tail down
    s_friend_count--;
    memset(&s_friends[s_friend_count], 0, sizeof(friend_ent_t));  // wipe the freed slot's stale key
    if (!persist_friends()) { ESP_LOGE(TAG, "friend persist failed"); return false; }
    ESP_LOGI(TAG, "removed friend 0x%04X (%u total)", id, s_friend_count);
    return true;
  }
  return false;                                     // not a friend → nothing to remove
}

bool identity_friend_pubkey(uint16_t id, uint8_t out_pub[CRYPTO_X25519_LEN]) {
  friend_ent_t* f = find_friend(id);
  if (!f) return false;
  memcpy(out_pub, f->pub, CRYPTO_X25519_LEN);
  return true;
}

bool identity_dm_key(uint16_t peer_id, uint8_t out_key[CRYPTO_DM_KEY_LEN]) {
  uint8_t peer_pub[CRYPTO_X25519_LEN];
  if (!s_ready || !identity_friend_pubkey(peer_id, peer_pub)) return false;
  return crypto_dm_derive(s_priv, peer_pub, out_key);
}
