// core/swarm_roster.h — the swarm's self/sibling MAC set (PROJECT BEE).
// Purpose: stop a BEE from reporting its OWN swarm as discoveries or threats. Without this
// the units detect each other (a sibling's BLE advertisement is a real device to ble_scan),
// which inflates Forage/obs counts and clutters the phone's Swarm Intel with our own gear —
// harmless at 5 units, actively misleading at a 50-unit con.
//
// How membership is known, with NO wire-format change:
//   * SELF — seeded at boot from this unit's STA (base) MAC.
//   * PEERS — learned from the source address of every AUTHENTICATED gossip frame heard
//     directly (core/espnow_io surfaces the ESP-NOW src). Range is symmetric: if we can hear
//     a sibling's BLE/WiFi to observe it, we can hear its ESP-NOW too — so this covers exactly
//     the siblings we would otherwise mis-report. Learning only post-auth means a spoofed
//     frame can't poison the roster.
//
// Members PERSIST to NVS (namespace "roster") and reload at boot, so a unit that has ever
// seen the swarm knows its members immediately — this closes the cold-start race where
// ble_scan could observe a sibling in the seconds before its first gossip frame arrives and
// it is learned. (ble_scan also holds its first ~3 s of publishing to cover a fresh unit's
// very first boot, when NVS is still empty.)
//
// Espressif aligns each chip's STA (base) MAC to a multiple of 4; the AP/BT/ETH interface
// MACs are base+1/+2/+3 with no carry. So masking the low two bits of ANY interface MAC
// yields that chip's base — one stored base covers all four interfaces (a sibling's BLE
// address is base+2 and masks to the same base).
//
// Applied today only in mod/ble_scan, the sole producer that can surface a sibling MAC:
// wifi_enum never sees sibling frames (BEEs don't beacon/probe-respond) and netscan's
// OBS_PORT carries the target IP, not a MAC. If ARP host MACs are ever shipped to the phone
// (roadmap), gate that producer here too.
#pragma once
#include <stdint.h>
#include <stdbool.h>

void    swarm_roster_init(void);                      // clear + seed this unit's own MAC
void    swarm_roster_learn(const uint8_t mac[6]);     // note a swarm member (any interface MAC)
bool    swarm_roster_contains(const uint8_t mac[6]);  // true = self or a known swarm member
uint8_t swarm_roster_count(void);                     // distinct chips known (status/debug)
