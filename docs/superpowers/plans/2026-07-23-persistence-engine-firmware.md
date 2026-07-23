# Persistence Engine — Firmware Core Implementation Plan (Plan A)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build the on-BEE persistence ("Shadow Detection") core — identifier-stability tiers, a rolling presence table with time- and location-persistence, the `OBS_SHADOW` observation + `TLV_SHADOW` wire record, and swarm-attributed (origin-keyed) location correlation — so a BEE raises `ANOM_SHADOW`-class hits headless and over the mesh.

**Architecture:** A new `mod/persist` feature module subscribes to the observation bus (`OBS_WIFI_STA`, `OBS_BLE_DEV`, tracker anomalies), classifies each device's identifier stability, tracks presence in a PSRAM rolling table across time windows and distinct locations (AP-fingerprint set + swarm `origin_id`), and publishes an `OBS_SHADOW` observation when a STABLE/TRACKER device crosses time AND location thresholds. Pure logic (classification, window math, location fingerprinting) lives in standalone files unit-tested off the hot path; the module file is thin glue.

**Tech Stack:** C++ (ESP-IDF + Arduino-shim dual build), PlatformIO, FreeRTOS queues (`bus_*`), NimBLE/esp_wifi observation producers already in place, PlatformIO Unity for tests.

## Global Constraints

- `bee_observation_t` must stay `<= 52` bytes and `evt_t` `<= 64` bytes (static_asserts in `evt.h`) — verbatim from the existing header; any new union arm must not violate these.
- The TLV record shape is `type(1) len(1) value(len)`, values **little-endian**; `proto/tlv.h` is authoritative and the Flutter app + every peer BEE decode it byte-for-byte. Do not vary encoding per transport.
- Existing wire vocabulary is frozen: do not reassign existing `obs_kind_t`, `anom_subtype_t`, `tlv_type_t`, or `command_op_t` values. New values append.
- `bus_subscribe` is called **only during `init()`** (single-threaded boot); `bus_publish` is safe from any task afterward and must never block.
- Never report a swarm sibling: any producer that can surface a sibling MAC gates on `swarm_roster_contains(mac)`.
- Module removal = delete the file + one `registry.cpp` line; `init()==false` disables cleanly.

---

## File Structure

- Create: `firmware/src/mod/persist/persist_classify.h` / `.cpp` — pure identifier-stability tier classification.
- Create: `firmware/src/mod/persist/persist_table.h` / `.cpp` — pure rolling presence table + time/location persistence math.
- Create: `firmware/src/mod/persist/persist_location.h` / `.cpp` — pure AP-fingerprint set + Jaccard "moved" detection.
- Create: `firmware/src/mod/persist/persist.cpp` — the `bee_module_t` glue (subscribe, tick, emit, status).
- Modify: `firmware/src/core/evt.h` — add `OBS_SHADOW` kind + `shadow` union arm + `ANOM_SHADOW` subtype.
- Modify: `firmware/src/proto/tlv.h` / `tlv.cpp` — add `TLV_SHADOW` encode/decode.
- Modify: `firmware/src/core/registry.cpp` — register `mod_persist`.
- Modify: `firmware/src/CMakeLists.txt` and `firmware-idf/src/CMakeLists.txt` — add the new sources (follow how `mod/ble_scan` sources are listed).
- Create: `firmware/test/test_persist/test_persist.cpp` — Unity tests for the pure logic.
- Create: `firmware/test/README.md` — how to run (`pio test -e native` or on-device fallback).
- Modify: `tools/bee_test_beacon/src/main.cpp` — add a persistent stable-address mode for location-persistence testing.

---

## Task 0: Stand up the Unity test environment

**Files:**
- Create: `firmware/test/test_persist/test_persist.cpp`
- Modify: `firmware/platformio.ini` (add a `[env:native]` test env if absent)

**Interfaces:**
- Produces: a working `pio test` cycle the later pure-logic tasks depend on.

- [ ] **Step 1: Add a native test env** to `firmware/platformio.ini`:

```ini
[env:native]
platform = native
build_flags = -std=gnu++17 -I src
test_framework = unity
```

- [ ] **Step 2: Write a trivial passing test** at `firmware/test/test_persist/test_persist.cpp`:

```cpp
#include <unity.h>
void setUp() {}
void tearDown() {}
static void test_harness_alive() { TEST_ASSERT_EQUAL_INT(4, 2 + 2); }
int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_harness_alive);
  return UNITY_END();
}
```

- [ ] **Step 3: Run it.**

Run: `cd firmware && pio test -e native`
Expected: PASS (`test_harness_alive`). If the host toolchain is missing on this machine, fall back to on-device: `pio test -e xiao_esp32s3_idf --filter test_persist` (uploads + runs on COM14 — reset caveat applies) and use that command for all later test steps.

- [ ] **Step 4: Commit.**

```bash
git add firmware/platformio.ini firmware/test/test_persist/test_persist.cpp
git commit -m "test: stand up Unity native test env for persistence engine"
```

---

## Task 1: Identifier-stability tier classification (pure)

**Files:**
- Create: `firmware/src/mod/persist/persist_classify.h`, `firmware/src/mod/persist/persist_classify.cpp`
- Test: `firmware/test/test_persist/test_persist.cpp`

**Interfaces:**
- Produces:
  - `enum persist_tier_t : uint8_t { TIER_RANDOMIZED = 0, TIER_STABLE = 1, TIER_TRACKER = 2 };`
  - `persist_tier_t persist_classify_wifi(const uint8_t mac[6]);`
  - `persist_tier_t persist_classify_ble(const uint8_t addr[6], bool is_tracker);`
  - Helper `bool persist_mac_is_random(const uint8_t mac[6]);` (locally-administered bit `0x02` of octet 0 set).

- [ ] **Step 1: Write the failing tests** (append to `test_persist.cpp`, add `RUN_TEST` lines in `main`):

```cpp
#include "mod/persist/persist_classify.h"
static void test_wifi_global_oui_is_stable() {
  uint8_t m[6] = {0x3c, 0x22, 0xfb, 0x01, 0x02, 0x03}; // bit0x02 clear => real OUI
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
  uint8_t a[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}; // top bits 0b00 => public/static-ish
  TEST_ASSERT_EQUAL_UINT8(TIER_STABLE, persist_classify_ble(a, false));
}
static void test_ble_rpa_no_tracker_is_random() {
  uint8_t a[6] = {0x40, 0x11, 0x22, 0x33, 0x44, 0x55};
  TEST_ASSERT_EQUAL_UINT8(TIER_RANDOMIZED, persist_classify_ble(a, false));
}
```

- [ ] **Step 2: Run to verify failure.**

Run: `cd firmware && pio test -e native`
Expected: FAIL (undefined `persist_classify_*`).

- [ ] **Step 3: Implement `persist_classify.h`:**

```cpp
#pragma once
#include <stdint.h>
#include <stdbool.h>
enum persist_tier_t : uint8_t { TIER_RANDOMIZED = 0, TIER_STABLE = 1, TIER_TRACKER = 2 };
bool         persist_mac_is_random(const uint8_t mac[6]);
persist_tier_t persist_classify_wifi(const uint8_t mac[6]);
persist_tier_t persist_classify_ble(const uint8_t addr[6], bool is_tracker);
```

- [ ] **Step 4: Implement `persist_classify.cpp`:**

```cpp
#include "mod/persist/persist_classify.h"
// A WiFi MAC with the locally-administered bit (0x02 of octet 0) set is a randomized/
// software address, untrustworthy for persistence. A cleared bit => a real vendor OUI.
bool persist_mac_is_random(const uint8_t mac[6]) { return (mac[0] & 0x02) != 0; }
persist_tier_t persist_classify_wifi(const uint8_t mac[6]) {
  return persist_mac_is_random(mac) ? TIER_RANDOMIZED : TIER_STABLE;
}
// BLE: a tracker signature wins regardless of address type (the payload betrays it, and a
// tracker following you IS the threat). Otherwise the top two bits of octet 0 give the
// address type: 0b01 = Resolvable Private Address (rotates => random); anything else we
// treat as public/static (stable enough to persist on).
persist_tier_t persist_classify_ble(const uint8_t addr[6], bool is_tracker) {
  if (is_tracker) return TIER_TRACKER;
  bool rpa = (addr[0] & 0xC0) == 0x40;
  return rpa ? TIER_RANDOMIZED : TIER_STABLE;
}
```

- [ ] **Step 5: Run to verify pass.**

Run: `cd firmware && pio test -e native`
Expected: PASS (all 5 classification tests).

- [ ] **Step 6: Commit.**

```bash
git add firmware/src/mod/persist/persist_classify.* firmware/test/test_persist/test_persist.cpp
git commit -m "feat(persist): identifier-stability tier classification"
```

---

## Task 2: Rolling presence table + persistence math (pure)

**Files:**
- Create: `firmware/src/mod/persist/persist_table.h`, `.cpp`
- Test: `firmware/test/test_persist/test_persist.cpp`

**Interfaces:**
- Consumes: `persist_tier_t` from Task 1.
- Produces:
  - `struct persist_dev_t { uint8_t mac[6]; uint8_t tier; uint16_t loc_mask; uint32_t first_ms; uint32_t last_ms; uint8_t windows; int8_t peak_rssi; bool used; };`
  - `void persist_table_init(persist_dev_t* slots, uint16_t cap);`
  - `persist_dev_t* persist_table_touch(const uint8_t mac[6], uint8_t tier, uint8_t loc_id, int8_t rssi, uint32_t now_ms);` — upsert; records the location bit and refreshes windows.
  - `uint8_t persist_window_count(const persist_dev_t* d, uint32_t now_ms);` — number of 5-min windows in the last 20 min the device was seen in (0..4).
  - `uint8_t persist_location_count(const persist_dev_t* d);` — popcount of `loc_mask`.
  - Constants: `PERSIST_WINDOW_MS = 300000`, `PERSIST_WINDOWS = 4`.

- [ ] **Step 1: Write failing tests** (append; add `RUN_TEST`s):

```cpp
#include "mod/persist/persist_table.h"
static persist_dev_t g_slots[8];
static void reset_table() { persist_table_init(g_slots, 8); }
static void test_touch_inserts_and_counts_one_window() {
  reset_table();
  uint8_t m[6] = {1,2,3,4,5,6};
  persist_dev_t* d = persist_table_touch(m, TIER_STABLE, /*loc*/0, -40, 1000);
  TEST_ASSERT_NOT_NULL(d);
  TEST_ASSERT_EQUAL_UINT8(1, persist_window_count(d, 1000));
  TEST_ASSERT_EQUAL_UINT8(1, persist_location_count(d)); // loc 0 set
}
static void test_distinct_locations_accumulate() {
  reset_table();
  uint8_t m[6] = {1,2,3,4,5,6};
  persist_table_touch(m, TIER_STABLE, 0, -40, 1000);
  persist_dev_t* d = persist_table_touch(m, TIER_STABLE, 3, -40, 2000);
  TEST_ASSERT_EQUAL_UINT8(2, persist_location_count(d)); // loc 0 and loc 3
}
static void test_windows_span_time() {
  reset_table();
  uint8_t m[6] = {1,2,3,4,5,6};
  persist_table_touch(m, TIER_STABLE, 0, -40, 0);
  persist_table_touch(m, TIER_STABLE, 0, -40, 300000);  // +5 min -> 2nd window
  persist_dev_t* d = persist_table_touch(m, TIER_STABLE, 0, -40, 600000); // +10 min -> 3rd
  TEST_ASSERT_EQUAL_UINT8(3, persist_window_count(d, 600000));
}
```

- [ ] **Step 2: Run to verify failure.**

Run: `cd firmware && pio test -e native`
Expected: FAIL (undefined `persist_table_*`).

- [ ] **Step 3: Implement `persist_table.h`:**

```cpp
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#define PERSIST_WINDOW_MS 300000u
#define PERSIST_WINDOWS   4
struct persist_dev_t {
  uint8_t  mac[6];
  uint8_t  tier;        // persist_tier_t
  uint16_t loc_mask;    // bit i set = seen at location id i (0..15)
  uint32_t first_ms;
  uint32_t last_ms;
  uint8_t  win_mask;    // rolling 4-window bitmap, MRU-shifted on each new window
  uint32_t win_base_ms; // window-0 start for win_mask
  int8_t   peak_rssi;
  bool     used;
};
void          persist_table_init(persist_dev_t* slots, uint16_t cap);
persist_dev_t* persist_table_touch(const uint8_t mac[6], uint8_t tier, uint8_t loc_id,
                                   int8_t rssi, uint32_t now_ms);
uint8_t       persist_window_count(const persist_dev_t* d, uint32_t now_ms);
uint8_t       persist_location_count(const persist_dev_t* d);
```

- [ ] **Step 4: Implement `persist_table.cpp`:**

```cpp
#include "mod/persist/persist_table.h"
static persist_dev_t* s_slots = nullptr;
static uint16_t s_cap = 0;
void persist_table_init(persist_dev_t* slots, uint16_t cap) {
  s_slots = slots; s_cap = cap;
  memset(slots, 0, sizeof(persist_dev_t) * cap);
}
static void roll_windows(persist_dev_t* d, uint32_t now_ms) {
  // Advance the 4-window bitmap so bit0 is the current 5-min window.
  while (now_ms - d->win_base_ms >= PERSIST_WINDOW_MS) {
    d->win_mask = (uint8_t)(d->win_mask << 1) & ((1u << PERSIST_WINDOWS) - 1);
    d->win_base_ms += PERSIST_WINDOW_MS;
  }
}
persist_dev_t* persist_table_touch(const uint8_t mac[6], uint8_t tier, uint8_t loc_id,
                                   int8_t rssi, uint32_t now_ms) {
  persist_dev_t* free_slot = nullptr; persist_dev_t* lru = nullptr;
  for (uint16_t i = 0; i < s_cap; i++) {
    persist_dev_t* d = &s_slots[i];
    if (!d->used) { if (!free_slot) free_slot = d; continue; }
    if (memcmp(d->mac, mac, 6) == 0) {
      roll_windows(d, now_ms);
      d->win_mask |= 1u; d->last_ms = now_ms; d->tier = tier;
      if (loc_id < 16) d->loc_mask |= (uint16_t)(1u << loc_id);
      if (rssi > d->peak_rssi) d->peak_rssi = rssi;
      return d;
    }
    if (!lru || d->last_ms < lru->last_ms) lru = d;
  }
  persist_dev_t* d = free_slot ? free_slot : lru; // evict LRU when full
  memset(d, 0, sizeof(*d));
  memcpy(d->mac, mac, 6);
  d->used = true; d->tier = tier; d->first_ms = d->last_ms = d->win_base_ms = now_ms;
  d->win_mask = 1u; d->peak_rssi = rssi;
  if (loc_id < 16) d->loc_mask = (uint16_t)(1u << loc_id);
  return d;
}
uint8_t persist_window_count(const persist_dev_t* d, uint32_t now_ms) {
  persist_dev_t tmp = *d; roll_windows(&tmp, now_ms);
  uint8_t n = 0, m = tmp.win_mask;
  while (m) { n += (m & 1u); m >>= 1; }
  return n;
}
uint8_t persist_location_count(const persist_dev_t* d) {
  uint8_t n = 0; uint16_t m = d->loc_mask;
  while (m) { n += (m & 1u); m >>= 1; }
  return n;
}
```

- [ ] **Step 5: Run to verify pass.**

Run: `cd firmware && pio test -e native`
Expected: PASS (3 table tests).

- [ ] **Step 6: Commit.**

```bash
git add firmware/src/mod/persist/persist_table.* firmware/test/test_persist/test_persist.cpp
git commit -m "feat(persist): rolling presence table with time/location persistence"
```

---

## Task 3: AP-fingerprint location (pure)

**Files:**
- Create: `firmware/src/mod/persist/persist_location.h`, `.cpp`
- Test: `firmware/test/test_persist/test_persist.cpp`

**Interfaces:**
- Produces:
  - `struct persist_locator_t { uint8_t cur[8][6]; uint8_t cur_n; uint8_t loc_id; };` — the current ambient AP-BSSID snapshot and the assigned local location id.
  - `void persist_locator_init(persist_locator_t* L);`
  - `uint8_t persist_locator_update(persist_locator_t* L, const uint8_t (*bssids)[6], uint8_t n);` — feed the current visible-AP set; returns the current `loc_id`, incrementing it when the set has changed enough (Jaccard similarity `< 0.5`).

- [ ] **Step 1: Write failing tests** (append; add `RUN_TEST`s):

```cpp
#include "mod/persist/persist_location.h"
static void test_same_aps_keep_location() {
  persist_locator_t L; persist_locator_init(&L);
  uint8_t aps[2][6] = {{1,1,1,1,1,1},{2,2,2,2,2,2}};
  uint8_t a = persist_locator_update(&L, aps, 2);
  uint8_t b = persist_locator_update(&L, aps, 2);
  TEST_ASSERT_EQUAL_UINT8(a, b); // unchanged environment => same location id
}
static void test_disjoint_aps_new_location() {
  persist_locator_t L; persist_locator_init(&L);
  uint8_t aps1[2][6] = {{1,1,1,1,1,1},{2,2,2,2,2,2}};
  uint8_t aps2[2][6] = {{9,9,9,9,9,9},{8,8,8,8,8,8}};
  uint8_t a = persist_locator_update(&L, aps1, 2);
  uint8_t b = persist_locator_update(&L, aps2, 2);
  TEST_ASSERT_NOT_EQUAL(a, b); // moved => new location id
}
```

- [ ] **Step 2: Run to verify failure.**

Run: `cd firmware && pio test -e native`
Expected: FAIL (undefined `persist_locator_*`).

- [ ] **Step 3: Implement `persist_location.h`:**

```cpp
#pragma once
#include <stdint.h>
#include <string.h>
struct persist_locator_t { uint8_t cur[8][6]; uint8_t cur_n; uint8_t loc_id; };
void    persist_locator_init(persist_locator_t* L);
uint8_t persist_locator_update(persist_locator_t* L, const uint8_t (*bssids)[6], uint8_t n);
```

- [ ] **Step 4: Implement `persist_location.cpp`:**

```cpp
#include "mod/persist/persist_location.h"
void persist_locator_init(persist_locator_t* L) { memset(L, 0, sizeof(*L)); }
static bool has_bssid(const uint8_t (*set)[6], uint8_t n, const uint8_t* b) {
  for (uint8_t i = 0; i < n; i++) if (memcmp(set[i], b, 6) == 0) return true;
  return false;
}
// Jaccard similarity of the previous vs. new AP set; below 0.5 == "moved" => new loc id.
uint8_t persist_locator_update(persist_locator_t* L, const uint8_t (*bssids)[6], uint8_t n) {
  if (n > 8) n = 8;
  uint8_t inter = 0;
  for (uint8_t i = 0; i < n; i++) if (has_bssid(L->cur, L->cur_n, bssids[i])) inter++;
  uint8_t uni = L->cur_n + n - inter;
  bool moved = (L->cur_n > 0) && (uni == 0 || (inter * 2) < uni); // similarity < 0.5
  if (moved) L->loc_id = (uint8_t)((L->loc_id + 1) & 0x0F); // 16 rolling location ids
  memcpy(L->cur, bssids, sizeof(uint8_t) * 6 * n); L->cur_n = n;
  return L->loc_id;
}
```

- [ ] **Step 5: Run to verify pass.**

Run: `cd firmware && pio test -e native`
Expected: PASS (2 locator tests).

- [ ] **Step 6: Commit.**

```bash
git add firmware/src/mod/persist/persist_location.* firmware/test/test_persist/test_persist.cpp
git commit -m "feat(persist): AP-fingerprint location via Jaccard change detection"
```

---

## Task 4: `OBS_SHADOW` observation kind + union arm

**Files:**
- Modify: `firmware/src/core/evt.h`

**Interfaces:**
- Produces: `OBS_SHADOW` in `obs_kind_t`; `ANOM_SHADOW = 9` in `anom_subtype_t`; a `shadow` union arm on `bee_observation_t`:
  `struct { uint8_t tier; uint8_t windows; uint8_t locations; uint8_t score; uint32_t first_ms; } shadow;`

- [ ] **Step 1: Add the kind + subtype + arm.** In `evt.h`, extend `obs_kind_t`:

```cpp
typedef enum : uint8_t {
  OBS_WIFI_AP = 0, OBS_WIFI_STA, OBS_BLE_DEV, OBS_PORT, OBS_CSI_EVENT, OBS_ANOMALY, OBS_SHADOW
} obs_kind_t;
```

Add to `anom_subtype_t` after `ANOM_BLE_FLOCK = 8`:

```cpp
  ANOM_SHADOW = 9,  // persistence engine: a device shadowing the operator across time+location
```

Add a union arm inside `bee_observation_t` (alongside `anom`):

```cpp
    // OBS_SHADOW: a persistence hit. mac = the shadowing device; rssi = peak; tier is the
    // identifier-stability class; windows/locations are the persistence counts; score 0..255.
    struct { uint8_t tier; uint8_t windows; uint8_t locations; uint8_t score; uint32_t first_ms; } shadow;
```

- [ ] **Step 2: Verify the size asserts still hold** by compiling the firmware:

Run: `cd firmware-idf && pio run -e xiao_esp32s3_idf`
Expected: SUCCESS (the `static_assert(sizeof(bee_observation_t) <= 52)` and `evt_t <= 64` do not trip — the `shadow` arm is 8 bytes, far under the `ssid[33]` arm).

- [ ] **Step 3: Commit.**

```bash
git add firmware/src/core/evt.h
git commit -m "feat(evt): OBS_SHADOW kind + ANOM_SHADOW subtype + shadow record arm"
```

---

## Task 5: `TLV_SHADOW` encode/decode (wire record)

**Files:**
- Modify: `firmware/src/proto/tlv.h`, `firmware/src/proto/tlv.cpp`
- Test: `firmware/test/test_persist/test_persist.cpp`

**Interfaces:**
- Consumes: `bee_observation_t` with `kind == OBS_SHADOW`.
- Produces: `TLV_SHADOW = 0x07` handled inside the existing `tlv_encode_obs` / `tlv_decode_obs` (round-trips a shadow observation). Wire value: `mac[6] rssi(i8) tier(u8) windows(u8) locations(u8) score(u8) first_ms(u32 LE)`.

- [ ] **Step 1: Write the failing round-trip test** (append; add `RUN_TEST`):

```cpp
#include "proto/tlv.h"
static void test_shadow_tlv_roundtrip() {
  bee_observation_t o = {};
  o.kind = OBS_SHADOW; o.rssi = -41;
  uint8_t mac[6] = {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF}; memcpy(o.mac, mac, 6);
  o.shadow.tier = TIER_TRACKER; o.shadow.windows = 4; o.shadow.locations = 2;
  o.shadow.score = 200; o.shadow.first_ms = 123456;
  uint8_t buf[64]; uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf));
  TEST_ASSERT_GREATER_THAN_UINT16(0, n);
  bee_observation_t r = {}; bool produced = false;
  uint16_t consumed = tlv_decode_obs(buf, n, &r, &produced);
  TEST_ASSERT_EQUAL_UINT16(n, consumed);
  TEST_ASSERT_TRUE(produced);
  TEST_ASSERT_EQUAL_UINT8(OBS_SHADOW, r.kind);
  TEST_ASSERT_EQUAL_INT8(-41, r.rssi);
  TEST_ASSERT_EQUAL_UINT8(TIER_TRACKER, r.shadow.tier);
  TEST_ASSERT_EQUAL_UINT8(2, r.shadow.locations);
  TEST_ASSERT_EQUAL_UINT32(123456, r.shadow.first_ms);
}
```

- [ ] **Step 2: Run to verify failure.**

Run: `cd firmware && pio test -e native`
Expected: FAIL (encode returns 0 / decode does not set `OBS_SHADOW`).

- [ ] **Step 3: Add the type** to `tlv.h` after `TLV_ANOM`:

```cpp
  TLV_SHADOW = 0x07, // mac[6] rssi(i8) tier(u8) windows(u8) locations(u8) score(u8) first_ms(u32)
                     //   persistence-engine hit (OBS_SHADOW). Little-endian first_ms.
```

- [ ] **Step 4: Implement encode/decode in `tlv.cpp`.** In `tlv_encode_obs`, add a `case OBS_SHADOW:` that writes `TLV_SHADOW`, a length byte `13`, then `mac(6) rssi(1) tier(1) windows(1) locations(1) score(1) first_ms(4 LE)`. In `tlv_decode_obs`, add a `case TLV_SHADOW:` that fills `o->kind = OBS_SHADOW`, the `mac`, `rssi`, and the `shadow` arm fields from those bytes and sets `*produced = true`. Follow the exact byte-cursor idiom already used by the `TLV_ANOM` case in the same file (read that case first and mirror its little-endian helpers).

- [ ] **Step 5: Run to verify pass.**

Run: `cd firmware && pio test -e native`
Expected: PASS (`test_shadow_tlv_roundtrip`).

- [ ] **Step 6: Commit.**

```bash
git add firmware/src/proto/tlv.h firmware/src/proto/tlv.cpp firmware/test/test_persist/test_persist.cpp
git commit -m "feat(tlv): TLV_SHADOW encode/decode for persistence hits"
```

> **Protocol note:** this byte layout is the authoritative shadow record. Before Plan B (app) decodes it, reconcile it against `docs/ARCHITECTURE.md` §4/§7 (the protocol-guardian pass the spec §7 calls for) — the mesh-propagation scope (do peer raw sightings gossip, or digests?) is decided there too.

---

## Task 6: The `mod/persist` module (glue)

**Files:**
- Create: `firmware/src/mod/persist/persist.cpp`
- Modify: `firmware/src/core/registry.cpp`
- Modify: `firmware/src/CMakeLists.txt`, `firmware-idf/src/CMakeLists.txt`

**Interfaces:**
- Consumes: `bus_subscribe`, `bus_publish`, `swarm_roster_contains`, the pure modules from Tasks 1–3, `OBS_SHADOW` from Task 4.
- Produces: `extern const bee_module_t mod_persist;` publishing `OBS_SHADOW` observations.

- [ ] **Step 1: Implement `persist.cpp`.** A `bee_module_t` named `"persist"` with `caps = CAP_USES_PSRAM`. In `init()`: allocate the `persist_dev_t` table in PSRAM (`heap_caps_malloc(sizeof(persist_dev_t)*cap, MALLOC_CAP_SPIRAM)`, cap 1024), `persist_table_init`, `persist_locator_init`, and `bus_subscribe(TOPIC_OBSERVATION, 32)`. In a FreeRTOS task drained from `start()`: for each event, ignore `swarm_roster_contains(o.mac)`; on `OBS_WIFI_AP` accumulate BSSID into the current AP-fingerprint snapshot and periodically call `persist_locator_update`; on `OBS_WIFI_STA` / `OBS_BLE_DEV` / tracker `OBS_ANOMALY` classify the tier (`persist_classify_wifi` / `persist_classify_ble` with `is_tracker = (kind==OBS_ANOMALY && subtype in AIRTAG..)`), `persist_table_touch(mac, tier, cur_loc_id, rssi, now)`, then if `tier != TIER_RANDOMIZED && persist_window_count >= 3 && persist_location_count >= 2` and not already alerted this window, publish an `OBS_SHADOW` observation (fill the `shadow` arm; score = clamp of windows*locations*tier-weight) and `ESP_LOGW`. Mirror the task/queue-drain shape of `mod/ble_scan`.

- [ ] **Step 2: Register the module.** In `registry.cpp` add `extern const bee_module_t mod_persist;` and append `&mod_persist,` to `s_modules[]` (after `&mod_ble_scan`). Add the three `persist_*.cpp` + `persist.cpp` sources to both `CMakeLists.txt` files next to the `mod/ble_scan` entries.

- [ ] **Step 3: Build.**

Run: `cd firmware-idf && pio run -e xiao_esp32s3_idf`
Expected: SUCCESS; link includes `mod/persist/*.o`.

- [ ] **Step 4: Flash + verify boot registration (COM14).**

Run: `cd firmware-idf && pio run -e xiao_esp32s3_idf -t upload --upload-port COM14`
Then open the monitor briefly (note: opening serial resets the S3): `pio device monitor -b 115200 --port COM14`
Expected: boot log lists `persist init ok` in the registry.

- [ ] **Step 5: Commit.**

```bash
git add firmware/src/mod/persist/persist.cpp firmware/src/core/registry.cpp firmware/src/CMakeLists.txt firmware-idf/src/CMakeLists.txt
git commit -m "feat(persist): mod/persist module — subscribe, correlate, emit OBS_SHADOW"
```

---

## Task 7: Swarm cross-node correlation (origin-keyed location)

**Files:**
- Modify: `firmware/src/mod/persist/persist.cpp`

**Interfaces:**
- Consumes: `evt_t.origin_id` (non-zero = a peer BEE re-published by gossip).

- [ ] **Step 1: Treat a peer sighting as a distinct location.** In the event loop, when `e.origin_id != 0`, derive a location id from the origin (e.g. `loc_id = 8 + (origin_id & 0x07)` — reserve ids 8–15 for peer vantage points, 0–7 for local AP-fingerprints) and pass that to `persist_table_touch` instead of the local `cur_loc_id`. A device seen locally AND by a peer now has `persist_location_count >= 2` and can escalate even while stationary.

- [ ] **Step 2: Build + flash + two-BEE check.** Build and flash COM14 as in Task 6. With a second BEE in the swarm and one stable-address beacon (Task 8) in range of both, confirm the connected BEE logs an `OBS_SHADOW` for the beacon MAC and never for a sibling MAC (`swarm_roster_contains` suppression).

Run: `cd firmware-idf && pio run -e xiao_esp32s3_idf -t upload --upload-port COM14`
Expected: `ANOM_SHADOW`/`BLE SNIFF`-style shadow log for the beacon; no sibling.

- [ ] **Step 3: Commit.**

```bash
git add firmware/src/mod/persist/persist.cpp
git commit -m "feat(persist): swarm origin_id as a location key for cross-node persistence"
```

---

## Task 8: Beacon tool — persistent stable-address mode

**Files:**
- Modify: `tools/bee_test_beacon/src/main.cpp`

**Interfaces:**
- Produces: a beacon build that advertises a **fixed public BLE address** with a stable name so it classifies as `TIER_STABLE` and can be used for time/location-persistence tests.

- [ ] **Step 1: Add a `SIG_PERSIST` mode.** Add a compile flag `#define PERSIST_MODE 0`; when set, in `setup()` call `NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_PUBLIC)` and advertise a fixed name (e.g. `"BEE-PERSIST-01"`) continuously (no cycling), so the address does not rotate. Document it in the tool README.

- [ ] **Step 2: Build for the S3 beacon.**

Run: `cd tools/bee_test_beacon && pio run -e xiao_esp32s3`
Expected: SUCCESS.

- [ ] **Step 3: Flash the beacon board (COM15 — NOT the BEE) and confirm it advertises a stable address** via its serial.

Run: `cd tools/bee_test_beacon && pio run -e xiao_esp32s3 -t upload --upload-port COM15`
Expected: serial shows the persistent stable-address advertisement.

- [ ] **Step 4: Commit.**

```bash
git add tools/bee_test_beacon/src/main.cpp tools/bee_test_beacon/README.md
git commit -m "feat(beacon): persistent stable-address mode for persistence testing"
```

---

## Task 9: End-to-end on-hardware verification

**Files:** none (verification only).

- [ ] **Step 1: Time-persistence.** With the stable-address beacon (Task 8) running near the BEE, leave it ~16 min; confirm the BEE logs a shadow hit once `windows >= 3` (a single AP-fingerprint won't satisfy `locations >= 2` alone — use the swarm path or two AP environments).
- [ ] **Step 2: Location-persistence (swarm).** Two BEEs + the beacon in range of both → shadow hit escalates; sibling never flagged.
- [ ] **Step 3: Honesty check.** A cycling (rotating-address) beacon or a phone must NOT produce a shadow headline (`TIER_RANDOMIZED` capped out).
- [ ] **Step 4: Record results** in the PR description; note any threshold that needs tuning against the soak-test noise floor (spec §12).

---

## Self-review notes

- **Spec coverage:** tiers (§3) → Task 1; time+location persistence (§4) → Tasks 2–3, 6; `OBS_SHADOW`/wire (§7) → Tasks 4–5; swarm origin-as-location + roster suppression (§9) → Tasks 6–7; standalone headless emit (§2.1, §5) → Task 6; test tooling (§10) → Tasks 0, 8, 9. RSSI tail-localization (§9) and firmware-vs-app correlation split (§12) are surfaced but their richer forms live in Plan B / a follow-up — the `peak_rssi` field is captured here to feed them.
- **App-side items** (SHADOW tab, GPS, notifications, foreground service, scoring UI) are **Plan B**, which consumes `TLV_SHADOW` from Task 5.
- **Environment risk:** Task 0 verifies the native Unity toolchain; if absent, all test steps fall back to on-device `pio test`.
