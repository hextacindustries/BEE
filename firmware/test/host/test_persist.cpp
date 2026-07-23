// Host unit tests for the persistence-engine pure logic (mod/persist/*). Compiled and run
// on the host by run.sh with g++ — no device, no PlatformIO. Tasks 1..5 of the firmware
// plan append their tests here and add RUN_TEST lines in main().
#include "unity_shim.h"
#include "mod/persist/persist_classify.h"

void setUp() {}
void tearDown() {}

static void test_harness_alive() { TEST_ASSERT_EQUAL_INT(4, 2 + 2); }

// ---- Task 1: identifier-stability tier classification -----------------------
static void test_wifi_global_oui_is_stable() {
  uint8_t m[6] = {0x3c, 0x22, 0xfb, 0x01, 0x02, 0x03}; // bit 0x02 clear => real OUI
  TEST_ASSERT_EQUAL_UINT8(TIER_STABLE, persist_classify_wifi(m));
}
static void test_wifi_locally_administered_is_random() {
  uint8_t m[6] = {0x3e, 0x22, 0xfb, 0x01, 0x02, 0x03}; // 0x3e has 0x02 set
  TEST_ASSERT_EQUAL_UINT8(TIER_RANDOMIZED, persist_classify_wifi(m));
}
static void test_ble_tracker_beats_random_address() {
  uint8_t a[6] = {0x40, 0x11, 0x22, 0x33, 0x44, 0x55}; // top bits 0b01 => RPA (random)
  TEST_ASSERT_EQUAL_UINT8(TIER_TRACKER, persist_classify_ble(a, /*is_tracker=*/true));
}
static void test_ble_public_is_stable() {
  uint8_t a[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}; // top bits 0b00 => public/static
  TEST_ASSERT_EQUAL_UINT8(TIER_STABLE, persist_classify_ble(a, false));
}
static void test_ble_rpa_no_tracker_is_random() {
  uint8_t a[6] = {0x40, 0x11, 0x22, 0x33, 0x44, 0x55};
  TEST_ASSERT_EQUAL_UINT8(TIER_RANDOMIZED, persist_classify_ble(a, false));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_harness_alive);
  RUN_TEST(test_wifi_global_oui_is_stable);
  RUN_TEST(test_wifi_locally_administered_is_random);
  RUN_TEST(test_ble_tracker_beats_random_address);
  RUN_TEST(test_ble_public_is_stable);
  RUN_TEST(test_ble_rpa_no_tracker_is_random);
  return UNITY_END();
}
