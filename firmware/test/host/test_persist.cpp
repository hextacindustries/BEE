// Host unit tests for the persistence-engine pure logic (mod/persist/*). Compiled and run
// on the host by run.sh with g++ — no device, no PlatformIO. Tasks 1..5 of the firmware
// plan append their tests here and add RUN_TEST lines in main().
#include "unity_shim.h"

void setUp() {}
void tearDown() {}

static void test_harness_alive() { TEST_ASSERT_EQUAL_INT(4, 2 + 2); }

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_harness_alive);
  return UNITY_END();
}
