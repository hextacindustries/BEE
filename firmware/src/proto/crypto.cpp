#include "proto/crypto.h"
#include "mbedtls/gcm.h"
#include "mbedtls/ecp.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/bignum.h"
#include "mbedtls/md.h"
#include "esp_log.h"
#include "esp_random.h"
#include <string.h>

static const char* TAG = "crypto";

// MVP swarm key: a baked development key so the DEFCON hand-out swarm meshes out of the
// box. §5.1 provisioning (QR pairing secret → HKDF → swarm key in NVS/LittleFS) will
// replace this, at which point crypto_init() prefers the provisioned key. This constant
// is NOT a secret worth protecting — the repo is public; rotate before any real use.
static const uint8_t DEV_SWARM_KEY[16] = {
  0xBE, 0xE5, 0x1A, 0x7C, 0x42, 0x0D, 0xEF, 0xC0,
  0x1D, 0x5E, 0xED, 0x5B, 0xEE, 0x11, 0x22, 0x33,
};

static mbedtls_gcm_context s_gcm;
static bool s_ok;

bool crypto_init(void) {
  if (s_ok) return true;
  mbedtls_gcm_init(&s_gcm);
  int r = mbedtls_gcm_setkey(&s_gcm, MBEDTLS_CIPHER_ID_AES, DEV_SWARM_KEY, 128);
  if (r != 0) { ESP_LOGE(TAG, "gcm_setkey %d", r); mbedtls_gcm_free(&s_gcm); return false; }
  s_ok = true;
  ESP_LOGI(TAG, "swarm key loaded (dev key, AES-128-GCM, HW-accelerated)");
  return true;
}

bool crypto_available(void) { return s_ok; }

bool crypto_seal(const uint8_t* aad, uint16_t aad_len,
                 uint8_t* payload, uint16_t len,
                 const uint8_t nonce[CRYPTO_NONCE_LEN], uint8_t tag[CRYPTO_TAG_LEN]) {
  if (!s_ok) return false;
  return mbedtls_gcm_crypt_and_tag(&s_gcm, MBEDTLS_GCM_ENCRYPT, len,
             nonce, CRYPTO_NONCE_LEN, aad, aad_len,
             payload, payload, CRYPTO_TAG_LEN, tag) == 0;
}

bool crypto_open(const uint8_t* aad, uint16_t aad_len,
                 uint8_t* payload, uint16_t len,
                 const uint8_t nonce[CRYPTO_NONCE_LEN], const uint8_t tag[CRYPTO_TAG_LEN]) {
  if (!s_ok) return false;
  return mbedtls_gcm_auth_decrypt(&s_gcm, len,
             nonce, CRYPTO_NONCE_LEN, aad, aad_len,
             tag, CRYPTO_TAG_LEN, payload, payload) == 0;
}

// ---- Directed-message crypto (X25519 + AES-256-GCM) -------------------------
// mbedTLS RNG shim over the ESP32-S3 hardware RNG (good entropy while the RF clock runs, which
// it always is here). Signature matches mbedtls' f_rng callback.
static int bee_f_rng(void*, unsigned char* out, size_t len) {
  esp_fill_random(out, len);
  return 0;
}

void crypto_random(uint8_t* out, uint32_t len) { esp_fill_random(out, len); }

// KDF: HMAC-SHA256 keyed by a domain-separation label over the raw ECDH secret. The X25519
// output is already high-entropy, so one HMAC pass is a sound message-key derivation (avoids a
// dependency on MBEDTLS_HKDF_C being enabled in the IDF mbedtls config).
static bool dm_kdf(const uint8_t secret[32], uint8_t out_key[CRYPTO_DM_KEY_LEN]) {
  static const char INFO[] = "PROJECT-BEE-DM-v1";
  const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!md) return false;
  return mbedtls_md_hmac(md, (const uint8_t*)INFO, sizeof(INFO) - 1,
                         secret, 32, out_key) == 0;   // SHA-256 → exactly 32 B
}

bool crypto_dm_keygen(uint8_t priv[CRYPTO_X25519_LEN], uint8_t pub[CRYPTO_X25519_LEN]) {
  mbedtls_ecp_group grp; mbedtls_mpi d; mbedtls_ecp_point Q;
  mbedtls_ecp_group_init(&grp); mbedtls_mpi_init(&d); mbedtls_ecp_point_init(&Q);
  bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
            mbedtls_ecdh_gen_public(&grp, &d, &Q, bee_f_rng, nullptr) == 0 &&
            mbedtls_mpi_write_binary_le(&d, priv, CRYPTO_X25519_LEN) == 0 &&
            mbedtls_mpi_write_binary_le(&Q.MBEDTLS_PRIVATE(X), pub, CRYPTO_X25519_LEN) == 0;
  mbedtls_ecp_point_free(&Q); mbedtls_mpi_free(&d); mbedtls_ecp_group_free(&grp);
  if (!ok) ESP_LOGE(TAG, "dm_keygen failed");
  return ok;
}

bool crypto_dm_derive(const uint8_t my_priv[CRYPTO_X25519_LEN],
                      const uint8_t peer_pub[CRYPTO_X25519_LEN],
                      uint8_t out_key[CRYPTO_DM_KEY_LEN]) {
  mbedtls_ecp_group grp; mbedtls_mpi d, z; mbedtls_ecp_point Qp;
  mbedtls_ecp_group_init(&grp); mbedtls_mpi_init(&d); mbedtls_mpi_init(&z);
  mbedtls_ecp_point_init(&Qp);
  uint8_t secret[32] = {0};
  bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
            mbedtls_mpi_read_binary_le(&d, my_priv, CRYPTO_X25519_LEN) == 0 &&
            mbedtls_mpi_read_binary_le(&Qp.MBEDTLS_PRIVATE(X), peer_pub, CRYPTO_X25519_LEN) == 0 &&
            mbedtls_mpi_lset(&Qp.MBEDTLS_PRIVATE(Z), 1) == 0 &&
            mbedtls_ecdh_compute_shared(&grp, &z, &Qp, &d, bee_f_rng, nullptr) == 0 &&
            mbedtls_mpi_write_binary_le(&z, secret, 32) == 0 &&
            dm_kdf(secret, out_key);
  memset(secret, 0, sizeof(secret));   // wipe the raw ECDH secret
  mbedtls_ecp_point_free(&Qp); mbedtls_mpi_free(&z); mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&grp);
  if (!ok) ESP_LOGE(TAG, "dm_derive failed");
  return ok;
}

bool crypto_dm_seal(const uint8_t key[CRYPTO_DM_KEY_LEN], const uint8_t* aad, uint16_t aad_len,
                    uint8_t* payload, uint16_t len,
                    const uint8_t nonce[CRYPTO_NONCE_LEN], uint8_t tag[CRYPTO_TAG_LEN]) {
  mbedtls_gcm_context c; mbedtls_gcm_init(&c);
  bool ok = mbedtls_gcm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
            mbedtls_gcm_crypt_and_tag(&c, MBEDTLS_GCM_ENCRYPT, len, nonce, CRYPTO_NONCE_LEN,
                                      aad, aad_len, payload, payload, CRYPTO_TAG_LEN, tag) == 0;
  mbedtls_gcm_free(&c);
  return ok;
}

bool crypto_dm_open(const uint8_t key[CRYPTO_DM_KEY_LEN], const uint8_t* aad, uint16_t aad_len,
                    uint8_t* payload, uint16_t len,
                    const uint8_t nonce[CRYPTO_NONCE_LEN], const uint8_t tag[CRYPTO_TAG_LEN]) {
  mbedtls_gcm_context c; mbedtls_gcm_init(&c);
  bool ok = mbedtls_gcm_setkey(&c, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
            mbedtls_gcm_auth_decrypt(&c, len, nonce, CRYPTO_NONCE_LEN, aad, aad_len,
                                     tag, CRYPTO_TAG_LEN, payload, payload) == 0;
  mbedtls_gcm_free(&c);
  return ok;
}

bool crypto_dm_selftest(void) {
  uint8_t privA[32], pubA[32], privB[32], pubB[32], kA[32], kB[32];
  if (!crypto_dm_keygen(privA, pubA) || !crypto_dm_keygen(privB, pubB)) return false;
  if (!crypto_dm_derive(privA, pubB, kA) || !crypto_dm_derive(privB, pubA, kB)) return false;
  if (memcmp(kA, kB, 32) != 0) { ESP_LOGE(TAG, "dm_selftest: key mismatch"); return false; }

  const char* msg = "swarm dm roundtrip";
  uint8_t buf[32]; uint16_t n = (uint16_t)strlen(msg);
  memcpy(buf, msg, n);
  uint8_t nonce[CRYPTO_NONCE_LEN], tag[CRYPTO_TAG_LEN];
  crypto_random(nonce, sizeof(nonce));
  const uint8_t aad[4] = {0xDE, 0xAD, 0xBE, 0xEF};
  if (!crypto_dm_seal(kA, aad, sizeof(aad), buf, n, nonce, tag)) return false;
  if (memcmp(buf, msg, n) == 0) { ESP_LOGE(TAG, "dm_selftest: not encrypted"); return false; }
  if (!crypto_dm_open(kB, aad, sizeof(aad), buf, n, nonce, tag)) {
    ESP_LOGE(TAG, "dm_selftest: open/tag failed"); return false;
  }
  if (memcmp(buf, msg, n) != 0) { ESP_LOGE(TAG, "dm_selftest: plaintext mismatch"); return false; }
  ESP_LOGI(TAG, "dm_selftest PASS (X25519 + AES-256-GCM)");
  return true;
}
