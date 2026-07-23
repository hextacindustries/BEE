// Host unit tests for the persistence-engine pure logic (mod/persist/*). Compiled and run
// on the host by run.sh with g++ — no device, no PlatformIO. Tasks 1..5 of the firmware
// plan append their tests here and add RUN_TEST lines in main().
#include "unity_shim.h"
#include "mod/persist/persist_classify.h"
#include "mod/persist/persist_table.h"
#include "mod/persist/persist_location.h"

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

// ---- Task 2: rolling presence table + persistence math ----------------------
static persist_dev_t g_slots[8];
static void reset_table() { persist_table_init(g_slots, 8); }

static void test_touch_inserts_and_counts_one_window() {
  reset_table();
  uint8_t m[6] = {1, 2, 3, 4, 5, 6};
  persist_dev_t* d = persist_table_touch(m, TIER_STABLE, /*loc*/ 0, -40, 1000);
  TEST_ASSERT_NOT_NULL(d);
  TEST_ASSERT_EQUAL_UINT8(1, persist_window_count(d, 1000));
  TEST_ASSERT_EQUAL_UINT8(1, persist_location_count(d)); // loc 0 set
}
static void test_distinct_locations_accumulate() {
  reset_table();
  uint8_t m[6] = {1, 2, 3, 4, 5, 6};
  persist_table_touch(m, TIER_STABLE, 0, -40, 1000);
  persist_dev_t* d = persist_table_touch(m, TIER_STABLE, 3, -40, 2000);
  TEST_ASSERT_EQUAL_UINT8(2, persist_location_count(d)); // loc 0 and loc 3
}
static void test_windows_span_time() {
  reset_table();
  uint8_t m[6] = {1, 2, 3, 4, 5, 6};
  persist_table_touch(m, TIER_STABLE, 0, -40, 0);
  persist_table_touch(m, TIER_STABLE, 0, -40, 300000);           // +5 min -> 2nd window
  persist_dev_t* d = persist_table_touch(m, TIER_STABLE, 0, -40, 600000); // +10 min -> 3rd
  TEST_ASSERT_EQUAL_UINT8(3, persist_window_count(d, 600000));
}

// ---- Task 3: AP-fingerprint location ----------------------------------------
static void test_same_aps_keep_location() {
  persist_locator_t L;
  persist_locator_init(&L);
  uint8_t aps[2][6] = {{1, 1, 1, 1, 1, 1}, {2, 2, 2, 2, 2, 2}};
  uint8_t a = persist_locator_update(&L, aps, 2);
  uint8_t b = persist_locator_update(&L, aps, 2);
  TEST_ASSERT_EQUAL_UINT8(a, b); // unchanged environment => same location id
}
static void test_disjoint_aps_new_location() {
  persist_locator_t L;
  persist_locator_init(&L);
  uint8_t aps1[2][6] = {{1, 1, 1, 1, 1, 1}, {2, 2, 2, 2, 2, 2}};
  uint8_t aps2[2][6] = {{9, 9, 9, 9, 9, 9}, {8, 8, 8, 8, 8, 8}};
  uint8_t a = persist_locator_update(&L, aps1, 2);
  uint8_t b = persist_locator_update(&L, aps2, 2);
  TEST_ASSERT_NOT_EQUAL(a, b); // moved => new location id
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_harness_alive);
  RUN_TEST(test_wifi_global_oui_is_stable);
  RUN_TEST(test_wifi_locally_administered_is_random);
  RUN_TEST(test_ble_tracker_beats_random_address);
  RUN_TEST(test_ble_public_is_stable);
  RUN_TEST(test_ble_rpa_no_tracker_is_random);
  RUN_TEST(test_touch_inserts_and_counts_one_window);
  RUN_TEST(test_distinct_locations_accumulate);
  RUN_TEST(test_windows_span_time);
  RUN_TEST(test_same_aps_keep_location);
  RUN_TEST(test_disjoint_aps_new_location);
  return UNITY_END();
}
