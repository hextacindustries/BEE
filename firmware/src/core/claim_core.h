// core/claim_core.h — the pure claim state machine, transport- and storage-free so it
// host-tests without NVS/SD/BLE. The IO layer (firmware-idf/src/core/claim.cpp) wraps this
// with persistence. See docs/superpowers/specs/2026-08-03-bee-claim-and-naming-design.md.
//
// Two states: UNCLAIMED (claimed=false; advertises BEE-<code>) and CLAIMED (claimed=true;
// owner latched, advertises name). The code is generated once and never regenerated; the
// owner is matched on the BLE identity address (addr_type + 6 bytes).
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
  bool    claimed;      // false = UNCLAIMED, true = CLAIMED (owner latched)
  uint8_t owner[7];     // BLE identity address: [0]=addr_type, [1..6]=addr (little-endian as NimBLE)
  char    code[7];      // 6 decimal digits + NUL — the BLE passkey, visible in the UNCLAIMED adv name
  char    name[21];     // operator name, ≤20 UTF-8 bytes + NUL (only meaningful while CLAIMED)
} claim_state_t;

// If code is empty, fill 6 zero-padded digits derived from seed (seed % 1000000). A code
// already present (loaded from NVS) is left untouched — never regenerate a claimed identity.
void claim_core_init(claim_state_t* s, uint32_t seed);

// Latch owner + set claimed if currently UNCLAIMED. Returns true iff this call newly claimed
// (first-to-claim wins); a call while already CLAIMED is a no-op returning false.
bool claim_core_latch_owner(claim_state_t* s, const uint8_t owner[7]);

// True iff CLAIMED and addr equals the latched owner (all 7 identity bytes).
bool claim_core_is_owner(const claim_state_t* s, const uint8_t addr[7]);

// Set the operator name, clamped to 20 bytes.
void claim_core_set_name(claim_state_t* s, const char* name);

// Revert to UNCLAIMED: clear claimed/owner/name. The code is preserved.
void claim_core_release(claim_state_t* s);
