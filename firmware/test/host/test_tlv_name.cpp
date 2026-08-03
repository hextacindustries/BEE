// Host round-trip test for the TLV_NAME record (swarm-visible operator name).
// Follows the local test_tlv_recon.cpp style: plain assert + a bespoke main, compiled
// against proto/tlv.cpp by run.sh (no PlatformIO / Unity dependency).
#include "proto/tlv.h"
#include <cassert>
#include <cstring>
#include <cstdio>

static void test_name_roundtrip() {
  uint8_t buf[32];
  uint16_t n = tlv_encode_name(0xBEEF, "Buzzby", buf, sizeof(buf));
  assert(n == 2 + 3 + 6);            // hdr(2) + node(2)+name_len(1)+name(6)
  assert(buf[0] == TLV_NAME);        // 0x21
  assert(buf[1] == 3 + 6);           // value len = node(2)+len(1)+6

  uint16_t node = 0;
  char name[21];
  bool produced = false;
  uint16_t c = tlv_decode_name(buf, n, &node, name, &produced);
  assert(produced && c == n);
  assert(node == 0xBEEF);
  assert(strcmp(name, "Buzzby") == 0);
}

static void test_name_truncates_to_20() {
  uint8_t buf[64];
  const char* long21 = "ABCDEFGHIJKLMNOPQRSTU"; // 21 chars
  uint16_t n = tlv_encode_name(1, long21, buf, sizeof(buf));
  assert(buf[1] == 3 + 20);          // name clamped to 20 on encode

  uint16_t node = 0;
  char name[21];
  bool produced = false;
  tlv_decode_name(buf, n, &node, name, &produced);
  assert(produced);
  assert(strlen(name) == 20);
  assert(strncmp(name, long21, 20) == 0);
}

static void test_name_truncated_frame_skips() {
  // A framed-but-short record (value len shorter than the claimed name) must not
  // over-read: decode reports not-produced but still consumes the framed bytes.
  uint8_t buf[8] = { TLV_NAME, 3, 0x01, 0x00, 5 /*claims 5 name bytes, none present*/, 0, 0, 0 };
  uint16_t node = 0;
  char name[21];
  bool produced = true;
  uint16_t c = tlv_decode_name(buf, 5, &node, name, &produced);
  assert(!produced && c == 2 + 3);
}

int main() {
  test_name_roundtrip();
  test_name_truncates_to_20();
  test_name_truncated_frame_skips();
  printf("test_tlv_name OK\n");
  return 0;
}
