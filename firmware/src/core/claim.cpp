#include "core/claim.h"
#include "core/storage.h"
#include "nvs.h"
#include "esp_random.h"   // esp_random (IDF 5.x — moved out of esp_system.h)
#include "esp_log.h"
#include <string.h>
#include <stdio.h>

static const char* TAG  = "claim";
static const char* NS   = "claim";   // NVS namespace (its own, like identity's "bee_id")
static const char* K_ST = "st";      // single blob: [magic:4 LE][ver:1][claim_state_t]

#define CLAIM_MIRROR  STORAGE_MOUNT_POINT "/claim.bin"
#define CLAIM_RELEASE STORAGE_MOUNT_POINT "/RELEASE"

// Versioned persistence envelope. Both NVS and the SD mirror store a 5-byte header
// (magic + schema version) ahead of the raw claim_state_t. Without this, any future field
// added to claim_state_t would change the blob length, read as "not loaded", and silently
// re-mint the code (mass-unclaim + passkey rotation on an OTA). With it, a version bump is an
// explicit, migratable event: bump CLAIM_VER and add a migration arm in unpack_blob.
static const uint32_t CLAIM_MAGIC = 0x314D4C43u;  // "CLM1"
static const uint8_t  CLAIM_VER   = 1;
#define CLAIM_HDR  5                               // magic(4) + ver(1)
#define CLAIM_BLOB (CLAIM_HDR + (int)sizeof(claim_state_t))

static claim_state_t s_state;
static bool          s_ready;

static void pack_blob(uint8_t* out) {              // out must be >= CLAIM_BLOB bytes
  out[0] = (uint8_t)(CLAIM_MAGIC);       out[1] = (uint8_t)(CLAIM_MAGIC >> 8);
  out[2] = (uint8_t)(CLAIM_MAGIC >> 16); out[3] = (uint8_t)(CLAIM_MAGIC >> 24);
  out[4] = CLAIM_VER;
  memcpy(out + CLAIM_HDR, &s_state, sizeof(s_state));
}

// Validate the envelope and load s_state. Rejects a wrong length/magic/version (first boot,
// corruption, or an un-migrated schema) so the caller mints a fresh code instead of trusting
// a mismatched layout.
static bool unpack_blob(const uint8_t* buf, size_t len) {
  if (len != (size_t)CLAIM_BLOB) return false;
  uint32_t magic = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                   ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
  if (magic != CLAIM_MAGIC || buf[4] != CLAIM_VER) return false;  // future: per-version migrate
  memcpy(&s_state, buf + CLAIM_HDR, sizeof(s_state));
  return true;
}

// NVS is authoritative. A short/absent/wrong-version blob (first boot / corrupt / future schema)
// reads as "not loaded" and we mint a fresh code.
static bool nvs_load(void) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
  uint8_t buf[CLAIM_BLOB];
  size_t len = sizeof(buf);
  esp_err_t e = nvs_get_blob(h, K_ST, buf, &len);
  nvs_close(h);
  return e == ESP_OK && unpack_blob(buf, len);
}

static bool nvs_save(void) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
  uint8_t buf[CLAIM_BLOB];
  pack_blob(buf);
  bool ok = nvs_set_blob(h, K_ST, buf, sizeof(buf)) == ESP_OK &&
            nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (!ok) ESP_LOGE(TAG, "NVS persist failed");
  return ok;
}

// Best-effort SD mirror. The card may be absent — NVS stays authoritative, so a mirror
// failure is only logged, never fatal. Same versioned envelope as NVS.
static void sd_mirror(void) {
  if (!storage_ready()) return;
  FILE* f = fopen(CLAIM_MIRROR, "wb");
  if (!f) { ESP_LOGW(TAG, "SD mirror open failed"); return; }
  uint8_t buf[CLAIM_BLOB];
  pack_blob(buf);
  fwrite(buf, 1, sizeof(buf), f);
  fclose(f);
}

static void persist(void) { nvs_save(); sd_mirror(); }

// /RELEASE marker: a local physical-access gesture (pull card, drop the file, reinsert,
// power-cycle) to recover a BEE whose owner phone is lost. Honored ONLY at boot, and NEVER
// accepted over the air. Consumes (deletes) the marker so it fires once.
static bool sd_release_marker_present(void) {
  if (!storage_ready()) return false;
  FILE* f = fopen(CLAIM_RELEASE, "rb");
  if (!f) return false;
  fclose(f);
  remove(CLAIM_RELEASE);
  return true;
}

void claim_init(void) {
  if (s_ready) return;
  memset(&s_state, 0, sizeof(s_state));

  bool loaded = nvs_load();
  bool had_code = s_state.code[0] != 0;
  claim_core_init(&s_state, esp_random());   // mints the code only if none loaded
  bool minted = !had_code;

  if (sd_release_marker_present()) {
    claim_core_release(&s_state);
    persist();
    ESP_LOGW(TAG, "SD /RELEASE honored — reverted to UNCLAIMED");
  } else if (minted || !loaded) {
    persist();                                // first boot / corrupt NVS → store the code
  }

  s_ready = true;
  ESP_LOGI(TAG, "claim %s, code=%s", s_state.claimed ? "CLAIMED" : "UNCLAIMED", s_state.code);
}

const claim_state_t* claim_get(void) { return &s_state; }

bool claim_latch_owner(const uint8_t owner[7]) {
  bool newly = claim_core_latch_owner(&s_state, owner);
  if (newly) {
    persist();
    ESP_LOGI(TAG, "claimed by owner %02X:%02X:%02X:%02X:%02X:%02X (type %u)",
             owner[1], owner[2], owner[3], owner[4], owner[5], owner[6], owner[0]);
  }
  return newly;
}

void claim_set_name(const char* name) {
  claim_core_set_name(&s_state, name);
  persist();
  ESP_LOGI(TAG, "name set to '%s'", s_state.name);
}

void claim_release(void) {
  claim_core_release(&s_state);
  persist();
  ESP_LOGW(TAG, "released — back to UNCLAIMED (BEE-%s)", s_state.code);
}

bool claim_is_owner(const uint8_t addr[7]) {
  return claim_core_is_owner(&s_state, addr);
}

void claim_gap_name(char* out, unsigned cap) {
  if (s_state.claimed && s_state.name[0]) snprintf(out, cap, "%s", s_state.name);
  else                                    snprintf(out, cap, "BEE-%s", s_state.code);
}
