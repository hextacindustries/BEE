// core/registry.h — the static list of feature modules the core boots.
// Adding a feature = one line in registry.cpp; that is the only edit outside the
// module's own file. Order is init/start order.
#pragma once
#include "core/module.h"

const bee_module_t* const* registry_modules(void);  // array of module pointers
uint8_t registry_count(void);

// Boot helpers, called by main once core services are up. init_all() runs every
// module's init(); a module returning false is dropped from the active set.
void registry_init_all(void);
void registry_start_all(void);
void registry_tick_all(uint32_t now_ms);

// Log each active module's status() JSON (diagnostics / bring-up). Cheap; call
// occasionally, not every loop.
void registry_log_status(void);
