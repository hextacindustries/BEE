#include "core/msg_box.h"
#include "proto/msg.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <string.h>

// One ring slot holds a whole directed frame + its length. Sized to the max sealed frame.
typedef struct {
  uint16_t len;
  uint8_t  buf[MSG_FRAME_MAX];
} msg_slot_t;

static QueueHandle_t s_tx;   // ble_bridge → gossip
static QueueHandle_t s_rx;   // gossip → ble_bridge

void msg_box_init(void) {
  if (!s_tx) s_tx = xQueueCreate(MSG_BOX_DEPTH, sizeof(msg_slot_t));
  if (!s_rx) s_rx = xQueueCreate(MSG_BOX_DEPTH, sizeof(msg_slot_t));
}

// Push helper: copy into a slot and enqueue without blocking. Drops (returns false) if the ring
// is full — best-effort delivery, no back-pressure onto the caller's task.
static bool push(QueueHandle_t q, const uint8_t* frame, uint16_t len) {
  if (!q || len == 0 || len > MSG_FRAME_MAX) return false;
  msg_slot_t s;
  s.len = len;
  memcpy(s.buf, frame, len);
  return xQueueSend(q, &s, 0) == pdTRUE;
}

static bool pop(QueueHandle_t q, uint8_t* out, uint16_t cap, uint16_t* len) {
  if (!q) return false;
  msg_slot_t s;
  if (xQueueReceive(q, &s, 0) != pdTRUE) return false;
  if (s.len > cap) return false;   // caller's buffer too small — drop rather than overflow
  memcpy(out, s.buf, s.len);
  *len = s.len;
  return true;
}

bool msg_box_tx_push(const uint8_t* frame, uint16_t len) { return push(s_tx, frame, len); }
bool msg_box_tx_pop(uint8_t* out, uint16_t cap, uint16_t* len) { return pop(s_tx, out, cap, len); }
bool msg_box_rx_push(const uint8_t* frame, uint16_t len) { return push(s_rx, frame, len); }
bool msg_box_rx_pop(uint8_t* out, uint16_t cap, uint16_t* len) { return pop(s_rx, out, cap, len); }
