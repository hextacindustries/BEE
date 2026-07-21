// core/msg_box.h — bounded RAM hand-off for directed-message frames (MVP #8, phase M2) between
// the phone-link (ble_bridge, which seals/opens under the pairwise DM key) and gossip (the sole
// owner of ESP-NOW TX/RX + relay). A directed frame is up to MSG_FRAME_MAX bytes — too big for
// the 64-byte Event Bus — so it rides this shared core service instead (the sanctioned non-bus
// channel, same as core/netscan_target). Two one-way rings:
//   tx: ble_bridge pushes a sealed MT_MSG inner frame       → gossip pops and broadcasts.
//   rx: gossip pushes a received MT_MSG inner frame for us   → ble_bridge pops and opens.
// Best-effort: both rings drop on overflow (directed messaging has no ACKs). Thread-safe (backed
// by FreeRTOS queues) so the gossip task (Core 1) and the ble task (Core 1) can share it safely.
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define MSG_BOX_DEPTH 6   // frames buffered per direction before the oldest-unread is dropped

// Bring up the two rings. Call once in boot BEFORE registry_init_all() (so gossip/ble_bridge can
// use it during init). Safe to call once; a failed alloc leaves the rings null and every push/pop
// simply returns false (messaging disabled, rest of the BEE unaffected).
void msg_box_init(void);

// Outbound (ble_bridge → gossip): frame is a sealed MT_MSG inner frame (≤ MSG_FRAME_MAX). Returns
// false if oversize, uninitialised, or the ring is full (dropped).
bool msg_box_tx_push(const uint8_t* frame, uint16_t len);
bool msg_box_tx_pop(uint8_t* out, uint16_t cap, uint16_t* len);   // gossip drains; false = empty

// Inbound (gossip → ble_bridge): frame is a received MT_MSG inner frame addressed to this BEE.
bool msg_box_rx_push(const uint8_t* frame, uint16_t len);
bool msg_box_rx_pop(uint8_t* out, uint16_t cap, uint16_t* len);   // ble_bridge drains; false = empty
