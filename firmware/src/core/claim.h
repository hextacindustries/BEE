// core/claim.h — persisted claim state (the IO wrapper around the pure claim_core state
// machine). Mirrors core/identity's load-or-generate-then-persist pattern: NVS is
// authoritative, the microSD holds a mirror + the /RELEASE physical-recovery marker.
// See docs/superpowers/specs/2026-08-03-bee-claim-and-naming-design.md.
#pragma once
#include "core/claim_core.h"

// Load claim state from NVS (namespace "claim"); generate + persist the 6-digit code on
// first boot; then honor an SD /RELEASE marker (force UNCLAIMED, delete the marker). Call
// once in boot after storage_init() and before advertising starts. Idempotent.
void claim_init(void);

// The current state (never null after claim_init). Read-only for callers.
const claim_state_t* claim_get(void);

// Latch owner if UNCLAIMED, persisting on a newly-claimed transition. Returns true iff this
// call newly claimed the BEE (first-to-claim wins).
bool claim_latch_owner(const uint8_t owner[7]);

// Set/rename the operator name (clamped to 20 bytes) and persist.
void claim_set_name(const char* name);

// Revert to UNCLAIMED (clear claimed/owner/name; keep the code) and persist.
void claim_release(void);

// True iff CLAIMED and addr (BLE identity: [0]=addr_type, [1..6]=address) is the latched
// owner. Convenience over claim_core_is_owner(claim_get(), addr).
bool claim_is_owner(const uint8_t addr[7]);

// Format the advertised GAP name for the current state into out (always NUL-terminated):
// the operator name when CLAIMED and named, else "BEE-<code>". Single source of truth for
// both ble_host's initial name and ble_bridge's per-advertise re-derive.
void claim_gap_name(char* out, unsigned cap);
