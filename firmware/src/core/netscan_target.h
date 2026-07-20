// core/netscan_target.h — transient, RAM-only STA target for the netscan module.
// The netscan picker (phone → ble_bridge) drops a chosen {SSID, passphrase} here and
// netscan reads it at scan start. A shared core service (like config/radio) so the
// writer (ble_bridge) and reader (netscan) stay decoupled — neither module calls the
// other. Mutex-guarded (writer = BLE task, reader = ns worker).
//
// SECURITY: the passphrase lives in RAM ONLY — never written to flash/NVS. It is lost
// on reboot, overwritten on each set, and cleared on demand. (The creds still cross an
// unauthenticated BLE link today; a bonded link is the tracked follow-up.)
#pragma once
#include <stddef.h>
#include <stdbool.h>

// Create the mutex. Call once from setup() before any module task runs.
void netscan_target_init(void);

// Set the current target. ssid is required (1..32 chars); pass may be "" for an OPEN
// network (else 1..63). Over-length input is truncated. An empty ssid clears the target.
void netscan_target_set(const char* ssid, const char* pass);

// Copy the current target out. Returns false (buffers untouched) if none is set.
// Recommended: ssid_cap >= 33, pass_cap >= 64.
bool netscan_target_get(char* ssid, size_t ssid_cap, char* pass, size_t pass_cap);

// Forget any target (reverts netscan to its auto OPEN-only behavior).
void netscan_target_clear(void);
