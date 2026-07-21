// mod_idf/ble_host — shared NimBLE host layer for the pure-IDF fork.
//
// The dual-stack build used NimBLE-Arduino, whose NimBLEDevice::init() is a shared,
// idempotent singleton that ble_bridge and ble_scan both lean on. Pure-IDF talks to the
// raw NimBLE host API (nimble_port_*, ble_hs_cfg, ble_gap_*). This file recreates that one
// shared controller: idempotent host init + security config, the host FreeRTOS task, and a
// ready-callback registry so both modules can (re)start their role on every controller sync.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "host/ble_uuid.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ble_ready_fn)(void);

// Idempotent. First call: nimble_port_init, configure LE Secure Connections + Just Works
// bonding (matches the dual-stack link security), init GAP/GATT services, set the device
// name, wire bond persistence. Safe to call from both modules' init().
bool ble_host_ensure_init(void);

// Register a callback invoked on every controller sync (initial + after a reset) — the
// point at which advertising/scanning may (re)start. Both roles register one.
void ble_host_register_ready(ble_ready_fn fn);

// Idempotent: launch the NimBLE host task. Call from module start(); the first call wins.
void ble_host_start(void);

// True once the controller has synced and our address type is known.
bool ble_host_synced(void);

// Our resolved own-address type (BLE_OWN_ADDR_*), valid after sync.
uint8_t ble_host_own_addr_type(void);

// Build one of PROJECT BEE's 128-bit UUIDs from its first group (e.g. 0xBEE00001) over the
// fixed base ........-B33F-4BEE-8EE0-000000000000. Byte-for-byte identical to the values the
// dual-stack build advertised (and the Flutter Queen mirrors). Returns by value; store it
// somewhere stable before pointing a ble_gatt_*_def at it.
ble_uuid128_t bee_uuid128(uint32_t group0);

#ifdef __cplusplus
}
#endif
