// core/bus.h — in-process publish/subscribe (ARCHITECTURE §1.1).
// Copy semantics: publish copies a fixed-size evt_t into each matching subscriber
// queue. Non-blocking — a full subscriber queue drops (counted), never stalls the
// publisher (an RX-side publisher must never block). Subscribe only during init
// (single-threaded boot); publish is safe from any task/core afterwards.
#pragma once
#include "core/evt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

void bus_init(void);

// Returns a queue the caller drains on its own task. topic_mask ORs topic_t bits.
// depth = number of evt_t slots. NULL if the subscriber table is full.
QueueHandle_t bus_subscribe(uint16_t topic_mask, uint16_t depth);

// Copy e into every subscriber whose mask matches topic. true if delivered to all
// matching queues; false if at least one was full (drop counted). Never blocks.
bool bus_publish(uint16_t topic, const evt_t* e);

uint32_t bus_dropped(void);  // cumulative drops across all subscribers
