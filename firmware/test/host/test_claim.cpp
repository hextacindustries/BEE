// Host test for the pure claim state machine (core/claim_core.*). No NVS/SD/BLE here —
// this is the transport-free logic. Plain assert + bespoke main, compiled by run.sh.
#include "core/claim_core.h"
#include <cassert>
#include <cstring>
#include <cstdio>

static void test_init_generates_6_digit_code() {
  claim_state_t s = {};
  claim_core_init(&s, 12345);
  assert(strlen(s.code) == 6);
  for (int i = 0; i < 6; i++) assert(s.code[i] >= '0' && s.code[i] <= '9');
  assert(!s.claimed);
}

static void test_init_keeps_existing_code() {
  // A code already loaded from NVS must survive re-init (never regenerate).
  claim_state_t s = {};
  strcpy(s.code, "004269");
  claim_core_init(&s, 999);
  assert(strcmp(s.code, "004269") == 0);
}

static void test_latch_owner_once() {
  claim_state_t s = {}; claim_core_init(&s, 1);
  uint8_t a[7] = {0, 1, 2, 3, 4, 5, 6};
  uint8_t b[7] = {0, 9, 9, 9, 9, 9, 9};
  assert(claim_core_latch_owner(&s, a));    // newly claimed
  assert(s.claimed);
  assert(!claim_core_latch_owner(&s, b));   // already claimed → no change
  assert(claim_core_is_owner(&s, a));
  assert(!claim_core_is_owner(&s, b));
}

static void test_is_owner_false_when_unclaimed() {
  claim_state_t s = {}; claim_core_init(&s, 3);
  uint8_t a[7] = {0, 1, 2, 3, 4, 5, 6};
  assert(!claim_core_is_owner(&s, a));      // no owner yet
}

static void test_set_name_clamps_to_20() {
  claim_state_t s = {}; claim_core_init(&s, 4);
  claim_core_set_name(&s, "ABCDEFGHIJKLMNOPQRSTU"); // 21 chars
  assert(strlen(s.name) == 20);
}

static void test_release_keeps_code_clears_owner() {
  claim_state_t s = {}; claim_core_init(&s, 2);
  char code0[7]; strcpy(code0, s.code);
  uint8_t a[7] = {0, 1, 2, 3, 4, 5, 6};
  claim_core_latch_owner(&s, a);
  claim_core_set_name(&s, "Buzzby");
  claim_core_release(&s);
  assert(!s.claimed);
  assert(strlen(s.name) == 0);
  assert(!claim_core_is_owner(&s, a));
  assert(strcmp(s.code, code0) == 0);       // code survives release
}

int main() {
  test_init_generates_6_digit_code();
  test_init_keeps_existing_code();
  test_latch_owner_once();
  test_is_owner_false_when_unclaimed();
  test_set_name_clamps_to_20();
  test_release_keeps_code_clears_owner();
  printf("test_claim OK\n");
  return 0;
}
