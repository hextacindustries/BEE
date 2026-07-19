// core/module.h — the one vtable every feature module implements (ARCHITECTURE
// §1.3). The core drives modules uniformly; removing a feature is deleting its file
// plus one registry entry. init()==false disables the module cleanly with zero
// effect on others. stop() always leaves the radio released and is idempotent.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "cJSON.h"

// Capability bits — what a module touches, so the core can reason about it.
enum {
  CAP_RADIO_WIFI = 1u << 0,
  CAP_RADIO_BLE  = 1u << 1,
  CAP_USES_PSRAM = 1u << 2,
  CAP_USES_USB   = 1u << 3,
  CAP_NEEDS_LORA = 1u << 4,
};

typedef struct {
  const char* name;
  uint32_t    caps;
  bool  (*init)(void);            // allocate, subscribe; false = disable cleanly
  void  (*start)(void);           // begin work (may radio_request)
  void  (*stop)(void);            // release radio, stop producing; crash-safe/idempotent
  void  (*tick)(uint32_t now_ms); // optional periodic hook (Core 1); may be NULL
  cJSON*(*status)(void);          // optional introspection for BLE/telemetry; may be NULL
} bee_module_t;
