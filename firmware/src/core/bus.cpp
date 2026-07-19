#include "core/bus.h"

#define BUS_MAX_SUBS 16

typedef struct { QueueHandle_t q; uint16_t mask; } sub_t;

static sub_t s_subs[BUS_MAX_SUBS];
static uint8_t s_nsubs;
static volatile uint32_t s_dropped;
// Guards the subscriber table. Registration is boot-time only, but publish can run
// from Core 0 (rx side) while another module still subscribes during its init(), so
// take the lock on both paths to be safe.
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

void bus_init(void) {
  taskENTER_CRITICAL(&s_mux);
  s_nsubs = 0;
  s_dropped = 0;
  taskEXIT_CRITICAL(&s_mux);
}

QueueHandle_t bus_subscribe(uint16_t topic_mask, uint16_t depth) {
  QueueHandle_t q = xQueueCreate(depth, sizeof(evt_t));
  if (!q) return NULL;
  taskENTER_CRITICAL(&s_mux);
  if (s_nsubs >= BUS_MAX_SUBS) {
    taskEXIT_CRITICAL(&s_mux);
    vQueueDelete(q);
    return NULL;
  }
  s_subs[s_nsubs++] = (sub_t){ q, topic_mask };
  taskEXIT_CRITICAL(&s_mux);
  return q;
}

bool bus_publish(uint16_t topic, const evt_t* e) {
  bool all = true;
  // Snapshot count under the lock, then send outside it — xQueueSend on a full
  // queue would spin under a critical section otherwise. Send is non-blocking.
  taskENTER_CRITICAL(&s_mux);
  uint8_t n = s_nsubs;
  taskEXIT_CRITICAL(&s_mux);
  for (uint8_t i = 0; i < n; i++) {
    if (!(s_subs[i].mask & topic)) continue;
    if (xQueueSend(s_subs[i].q, e, 0) != pdTRUE) {
      s_dropped++;
      all = false;
    }
  }
  return all;
}

uint32_t bus_dropped(void) { return s_dropped; }
