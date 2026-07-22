#include "proto/msg.h"
#include <string.h>

static inline void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8); }
static inline uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

uint16_t msg_frame_pack(uint16_t dest, uint16_t src, uint16_t msg_id, uint8_t kind,
                        const uint8_t nonce[MSG_NONCE_LEN],
                        const uint8_t* ct, uint8_t ct_len,
                        const uint8_t tag[MSG_TAG_LEN],
                        uint8_t* buf, uint16_t cap) {
  if (ct_len > MSG_TEXT_MAX) return 0;
  uint16_t total = (uint16_t)(MSG_FRAME_HDR + ct_len + MSG_TAG_LEN);
  if (total > cap) return 0;
  wr16(buf + 0, dest);
  wr16(buf + 2, src);
  wr16(buf + 4, msg_id);
  buf[6] = kind;
  memcpy(buf + 7, nonce, MSG_NONCE_LEN);
  buf[19] = ct_len;
  if (ct_len) memcpy(buf + MSG_FRAME_HDR, ct, ct_len);
  memcpy(buf + MSG_FRAME_HDR + ct_len, tag, MSG_TAG_LEN);
  return total;
}

bool msg_frame_unpack(const uint8_t* buf, uint16_t len,
                      uint16_t* dest, uint16_t* src, uint16_t* msg_id, uint8_t* kind,
                      uint8_t nonce[MSG_NONCE_LEN],
                      const uint8_t** ct, uint8_t* ct_len,
                      uint8_t tag[MSG_TAG_LEN]) {
  if (len < MSG_FRAME_HDR + MSG_TAG_LEN) return false;      // too short for even an empty message
  uint8_t clen = buf[19];
  if (clen > MSG_TEXT_MAX) return false;                    // implausible length
  if ((uint16_t)(MSG_FRAME_HDR + clen + MSG_TAG_LEN) != len) return false;  // length must be exact
  *dest = rd16(buf + 0);
  *src  = rd16(buf + 2);
  *msg_id = rd16(buf + 4);
  *kind = buf[6];
  memcpy(nonce, buf + 7, MSG_NONCE_LEN);
  *ct = buf + MSG_FRAME_HDR;
  *ct_len = clen;
  memcpy(tag, buf + MSG_FRAME_HDR + clen, MSG_TAG_LEN);
  return true;
}
