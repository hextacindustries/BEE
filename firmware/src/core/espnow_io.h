// core/espnow_io.h — ESP-NOW transport plumbing (ARCHITECTURE §1 table, Core 0).
// A shared facility like core/rx: the `gossip` module drives it (enqueue TX, drain the
// RX ring); nothing else touches ESP-NOW. It owns a RADIO_MESH lease so broadcasts leave
// only inside the home-channel rendezvous window (§4.3). NOT a registry module —
// gossip_init() brings it up on demand, so deleting gossip removes ESP-NOW entirely.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define ESPNOW_FRAME_MAX 250                 // ESP-NOW payload ceiling
// src = the sender's WiFi MAC (the ESP-NOW source of a received frame). RX-only: it lets
// gossip learn swarm siblings (core/swarm_roster) with no wire-format change. Unused on TX.
typedef struct { uint8_t len; uint8_t src[6]; uint8_t buf[ESPNOW_FRAME_MAX]; } espnow_frame_t;

bool          espnow_io_init(void);          // esp_now_init + broadcast peer + RX cb; idempotent
void          espnow_io_start(void);         // request the RADIO_MESH lease (TX window)
void          espnow_io_stop(void);          // release the lease; idempotent
QueueHandle_t espnow_io_rx_ring(void);       // inbound frames; gossip drains on Core 1
bool          espnow_io_enqueue_tx(const uint8_t* buf, uint8_t len);  // sent next mesh window
uint32_t      espnow_io_rx_dropped(void);
uint32_t      espnow_io_tx_dropped(void);
