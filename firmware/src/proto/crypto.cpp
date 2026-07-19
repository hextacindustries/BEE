#include "proto/crypto.h"
#include "mbedtls/gcm.h"
#include "esp_log.h"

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
