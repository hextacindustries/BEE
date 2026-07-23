// Minimal Unity-compatible shim so the persistence-engine pure-logic tests compile and run
// with a plain host g++ (no PlatformIO / no Unity dependency). Only the assert macros the
// tests actually use are provided. A failing assert prints the location and increments a
// counter; main() returns the count (0 == all passed) so run.sh exits non-zero on failure.
#pragma once
#include <cstdio>
#include <cstdint>

static int         g_fail = 0;
static const char* g_cur  = "";

void setUp();
void tearDown();

static inline void _chk(bool ok, const char* what) {
  if (!ok) { std::printf("  FAIL [%s]: %s\n", g_cur, what); g_fail++; }
}

#define UNITY_BEGIN() (g_fail = 0)
#define UNITY_END()   (std::printf(g_fail ? "RESULT: FAIL (%d)\n" : "RESULT: OK\n", g_fail), g_fail)
#define RUN_TEST(fn)  do { g_cur = #fn; setUp(); fn(); tearDown(); } while (0)

#define TEST_ASSERT_TRUE(x)                 _chk((x), "TRUE " #x)
#define TEST_ASSERT_NOT_NULL(x)             _chk((x) != nullptr, "NOT_NULL " #x)
#define TEST_ASSERT_EQUAL_INT(e, a)         _chk((long)(e) == (long)(a), "EQ_INT " #e "==" #a)
#define TEST_ASSERT_EQUAL_UINT8(e, a)       _chk((uint8_t)(e) == (uint8_t)(a), "EQ_U8 " #e "==" #a)
#define TEST_ASSERT_EQUAL_INT8(e, a)        _chk((int8_t)(e) == (int8_t)(a), "EQ_I8 " #e "==" #a)
#define TEST_ASSERT_EQUAL_UINT16(e, a)      _chk((uint16_t)(e) == (uint16_t)(a), "EQ_U16 " #e "==" #a)
#define TEST_ASSERT_EQUAL_UINT32(e, a)      _chk((uint32_t)(e) == (uint32_t)(a), "EQ_U32 " #e "==" #a)
#define TEST_ASSERT_GREATER_THAN_UINT16(t, a) _chk((uint16_t)(a) > (uint16_t)(t), "GT_U16 " #a ">" #t)
#define TEST_ASSERT_NOT_EQUAL(a, b)         _chk((a) != (b), "NOT_EQUAL " #a "!=" #b)
