# BEE Connection Claim + Naming — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A BEE ships UNCLAIMED (advertises `BEE-<6-digit-code>`, pairs via the code as a BLE passkey); the first phone to pair becomes its exclusive owner, the BEE takes an app-assigned swarm-wide name (`Buzzby`), and refuses control from anyone else until released (app button or microSD `/RELEASE`).

**Architecture:** BLE passkey (MITM) pairing with the code injected as the peripheral's passkey; a persisted two-state claim model (UNCLAIMED/CLAIMED) with owner-address exclusivity enforced at GAP connect; two new WRITE_ENC command ops (`SetName`, `Release`) on the existing Command characteristic; a new `TLV_NAME` gossip record propagating names across the ESP-NOW swarm to every connected app.

**Tech Stack:** ESP-IDF + NimBLE (C++, `firmware-idf` + shared `firmware/src`), custom TLV wire protocol, Flutter + flutter_blue_plus (Dart, `mobile-app`). Firmware host tests via PlatformIO `test/host`. Dart tests via `flutter test`.

## Global Constraints

- **Spec:** `docs/superpowers/specs/2026-08-03-bee-claim-and-naming-design.md` — authoritative.
- **Recon-only:** never reintroduce transmit/injection capability. STINGER/offensive UI stays out of the app.
- **Name bound:** ≤20 UTF-8 bytes everywhere (adv name, `SetName` payload, `TLV_NAME` record).
- **Code:** 6 decimal digits, zero-padded `000000`–`999999`; it IS the BLE passkey.
- **New wire values (fixed):** `TLV_NAME = 0x21`; `CMD_SET_NAME = 0x0060`; `CMD_RELEASE = 0x0061`.
- **Real security = bond exclusivity (trust-on-first-use).** The code is visible in the adv name; it is not a strong secret. Do not add code paths that depend on the code being secret.
- **Owner match uses the BLE identity address** (bonding distributes IRK; RPAs resolve to it). Never match on the connect-time (possibly random) address.
- **SD `/RELEASE` marker is honored ONLY at boot as a local physical gesture** — never accept a release/claim instruction over the air except the owner's `CMD_RELEASE`.
- Firmware C++ serializer and Dart deserializer for `TLV_NAME` must be updated together and kept byte-identical.

---

## File Structure

**Protocol (Phase 1)**
- `firmware/src/proto/tlv.h` — add `TLV_NAME = 0x21` to the type enum + doc line.
- `firmware/src/proto/tlv.cpp` — add `tlv_encode_name()` + decode arm in `decodeTlv`.
- `firmware/src/proto/tlv.h` — declare `tlv_encode_name()`.
- `firmware/src/core/evt.h` — add `CMD_SET_NAME`, `CMD_RELEASE` to the command-op enum + a `TOPIC_NAME` bus topic and a `name_evt_t`.
- `firmware/test/host/test_tlv_name.cpp` — host round-trip test (new).
- `mobile-app/lib/protocol/tlv.dart` — decode `TLV_NAME` (0x21) into a record.
- `mobile-app/lib/protocol/wire.dart` — add `setName`/`release` to `BeeCommand`; add `buildSetName()`.
- `mobile-app/test/tlv_name_test.dart` — Dart decode test (new).
- `docs/ARCHITECTURE.md`, `docs/PROTOCOL.md` — document `TLV_NAME` + the two ops.

**Firmware claim/naming (Phase 2)**
- `firmware/src/core/claim.h` / `firmware-idf/src/core/claim.cpp` — pure claim state + NVS/SD persistence (new; host-testable core split from IO).
- `firmware/test/host/test_claim.cpp` — host test for the claim state machine (new).
- `firmware-idf/src/mod_idf/ble_host.cpp` — passkey pairing config + passkey-inject callback + code gen.
- `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` — advertising name from claim state; claim latch on pairing-complete; owner-exclusivity on connect; `CMD_SET_NAME`/`CMD_RELEASE` handlers; SD mirror + boot recovery.

**App claim/naming (Phase 2)**
- `mobile-app/lib/services/ble_service.dart` — bond/claim flow, `setName()`, `releaseBee()`, claimed/owner state, name from BEE.
- `mobile-app/lib/bee_names.dart` — wordlist + picker (new, pure Dart).
- `mobile-app/test/bee_names_test.dart` — picker test (new).
- `mobile-app/lib/main.dart` — scan-row claimed/unclaimed rendering, claim flow UX, rename→SetName, Release button, error states.

**Swarm propagation (Phase 3)**
- `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` + `firmware/src/mod/gossip/gossip.cpp` — emit self `TLV_NAME` periodically/on-change; relay peer `TLV_NAME` to the app (new `TOPIC_NAME` → `add_name`).
- `mobile-app/lib/services/ble_service.dart` — store peer names by `originId` on `PeerState`.
- `mobile-app/lib/main.dart` — SWARM view shows peer names.

---

## PHASE 1 — Protocol

### Task 1: `TLV_NAME` C++ encode/decode + host test

**Files:**
- Modify: `firmware/src/proto/tlv.h` (enum + declaration)
- Modify: `firmware/src/proto/tlv.cpp` (encode + decode arm)
- Test: `firmware/test/host/test_tlv_name.cpp` (create)

**Interfaces:**
- Produces: `uint16_t tlv_encode_name(uint16_t node_id, const char* name, uint8_t* buf, uint16_t cap);` writing `[TLV_NAME][len][node_lo][node_hi][name_len][name...]` where the TLV `len` = `3 + name_len`. Decode fills a new `TlvRecord` field: `bool is_name; uint16_t name_node; char name_str[21];`.

- [ ] **Step 1: Write the failing host test**

Create `firmware/test/host/test_tlv_name.cpp`:
```cpp
#include <unity.h>
#include <string.h>
#include "proto/tlv.h"

void test_name_roundtrip(void) {
  uint8_t buf[32];
  uint16_t n = tlv_encode_name(0xBEEF, "Buzzby", buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT8(0x21, buf[0]);          // TLV_NAME
  TEST_ASSERT_EQUAL_UINT8(3 + 6, buf[1]);         // len = node(2)+name_len(1)+6
  TlvRecord r = decodeTlv(buf, 0);
  TEST_ASSERT_EQUAL_UINT16(n, r.total);
  TEST_ASSERT_TRUE(r.is_name);
  TEST_ASSERT_EQUAL_UINT16(0xBEEF, r.name_node);
  TEST_ASSERT_EQUAL_STRING("Buzzby", r.name_str);
}

void test_name_truncates_to_20(void) {
  uint8_t buf[64];
  const char* long21 = "ABCDEFGHIJKLMNOPQRSTU"; // 21 chars
  tlv_encode_name(1, long21, buf, sizeof(buf));
  TlvRecord r = decodeTlv(buf, 0);
  TEST_ASSERT_EQUAL_UINT8(20, strlen(r.name_str)); // clamped to 20
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_name_roundtrip);
  RUN_TEST(test_name_truncates_to_20);
  return UNITY_END();
}
```

- [ ] **Step 2: Run it to confirm it fails to compile/link**

Run: `cd firmware && pio test -e host -f test_tlv_name`
Expected: FAIL — `tlv_encode_name` undefined, `TlvRecord` has no `is_name`.

- [ ] **Step 3: Add the enum + struct fields + declaration**

In `firmware/src/proto/tlv.h`, add to the type enum after `TLV_ORIGIN`:
```cpp
  TLV_NAME = 0x21,  // node_id(u16) name_len(u8) name[..]  — swarm-visible operator name
```
Add to the `TlvRecord` struct (near the obs fields):
```cpp
  bool     is_name = false;
  uint16_t name_node = 0;
  char     name_str[21] = {0};   // ≤20 bytes + NUL
```
Declare near the other encoders:
```cpp
uint16_t tlv_encode_name(uint16_t node_id, const char* name, uint8_t* buf, uint16_t cap);
```

- [ ] **Step 4: Implement encode + decode**

In `firmware/src/proto/tlv.cpp`, add the encoder:
```cpp
uint16_t tlv_encode_name(uint16_t node_id, const char* name, uint8_t* buf, uint16_t cap) {
  uint8_t nl = (uint8_t)strnlen(name, 20);
  uint16_t total = 2 + 3 + nl;
  if (cap < total) return 0;
  buf[0] = TLV_NAME;
  buf[1] = (uint8_t)(3 + nl);
  buf[2] = (uint8_t)(node_id & 0xFF);
  buf[3] = (uint8_t)(node_id >> 8);
  buf[4] = nl;
  memcpy(buf + 5, name, nl);
  return total;
}
```
In `decodeTlv`, add a `case TLV_NAME:` in the type switch:
```cpp
    case TLV_NAME: {
      if (len < 3) return TlvRecord(total);      // framed-but-short → skip
      uint16_t node = buf[v] | (buf[v + 1] << 8);
      uint8_t nl = buf[v + 2];
      if (nl > 20) nl = 20;
      if (3 + nl > len) return TlvRecord(total);
      TlvRecord r(total);
      r.is_name = true;
      r.name_node = node;
      memcpy(r.name_str, buf + v + 3, nl);
      r.name_str[nl] = 0;
      return r;
    }
```

- [ ] **Step 5: Run the test to confirm it passes**

Run: `cd firmware && pio test -e host -f test_tlv_name`
Expected: PASS (2 tests).

- [ ] **Step 6: Commit**

```bash
git add firmware/src/proto/tlv.h firmware/src/proto/tlv.cpp firmware/test/host/test_tlv_name.cpp
git commit -m "feat(proto): TLV_NAME record for swarm operator names"
```

### Task 2: Command ops + bus topic (firmware)

**Files:**
- Modify: `firmware/src/core/evt.h` (command-op enum + `TOPIC_NAME` + `name_evt_t`)

**Interfaces:**
- Produces: `CMD_SET_NAME = 0x0060`, `CMD_RELEASE = 0x0061`; `TOPIC_NAME` bit; `struct name_evt_t { uint16_t node_id; char name[21]; }` in the evt union as `.u.name`.

- [ ] **Step 1: Add the ops and topic**

In `firmware/src/core/evt.h`, extend the command-op enum:
```cpp
  CMD_SET_NAME = 0x0060,   // owner sets/renames the BEE (WRITE_ENC); payload {len:u8, utf8[len]}
  CMD_RELEASE  = 0x0061,   // owner unbonds this BEE (WRITE_ENC); reverts to UNCLAIMED
```
Add a topic bit alongside the others (next free bit) and the event struct + union member:
```cpp
// ... #define TOPIC_NAME (1u << N)  with N = next free bit
struct name_evt_t { uint16_t node_id; char name[21]; };
// in the evt_t union: name_evt_t name;
```

- [ ] **Step 2: Build the firmware to confirm it compiles**

Run: `cd firmware-idf && pio run`
Expected: SUCCESS (no functional change yet, just new constants).

- [ ] **Step 3: Commit**

```bash
git add firmware/src/core/evt.h
git commit -m "feat(proto): CMD_SET_NAME/CMD_RELEASE ops + TOPIC_NAME bus topic"
```

### Task 3: Dart `TLV_NAME` decode + command builders + test

**Files:**
- Modify: `mobile-app/lib/protocol/tlv.dart` (decode 0x21)
- Modify: `mobile-app/lib/protocol/wire.dart` (`BeeCommand.setName/release`, `buildSetName`)
- Test: `mobile-app/test/tlv_name_test.dart` (create)

**Interfaces:**
- Consumes: byte layout from Task 1.
- Produces: a decoded `TlvName(nodeId, name)` surfaced by the tlv parser; `BeeCommand.setName(0x0060)`, `BeeCommand.release(0x0061)`; `Uint8List buildSetName(String name)` → `[0x60,0x00, len, utf8...]`.

- [ ] **Step 1: Write the failing test**

Create `mobile-app/test/tlv_name_test.dart`:
```dart
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/protocol/wire.dart';

void main() {
  test('buildSetName lays out {op, len, utf8}', () {
    final b = buildSetName('Buzzby');
    expect(b[0], 0x60);
    expect(b[1], 0x00);
    expect(b[2], 6);
    expect(String.fromCharCodes(b.sublist(3)), 'Buzzby');
  });

  test('buildSetName clamps to 20 bytes', () {
    final b = buildSetName('ABCDEFGHIJKLMNOPQRSTU'); // 21
    expect(b[2], 20);
  });
}
```

- [ ] **Step 2: Run it to confirm it fails**

Run: `cd mobile-app && flutter test test/tlv_name_test.dart`
Expected: FAIL — `buildSetName` undefined.

- [ ] **Step 3: Add the enum entries + builder**

In `mobile-app/lib/protocol/wire.dart`, extend `BeeCommand`:
```dart
  clearBle(0x0051),
  setName(0x0060),
  release(0x0061);
```
Add:
```dart
/// Command payload for CMD_SET_NAME: {op:u16, len:u8, utf8[len]}. Name clamped to 20 bytes.
Uint8List buildSetName(String name) {
  final utf8Bytes = utf8.encode(name);
  final clamped = utf8Bytes.length > 20 ? utf8Bytes.sublist(0, 20) : utf8Bytes;
  final bd = BytesBuilder();
  final head = ByteData(2)..setUint16(0, BeeCommand.setName.op, Endian.little);
  bd.add(head.buffer.asUint8List());
  bd.addByte(clamped.length);
  bd.add(clamped);
  return bd.toBytes();
}
```
(ensure `import 'dart:convert';` for `utf8`.)

- [ ] **Step 4: Add `TLV_NAME` decode in `tlv.dart`**

In `mobile-app/lib/protocol/tlv.dart`, add a case for type `0x21` that reads `nodeId = buf[v] | buf[v+1]<<8`, `nameLen = buf[v+2]` (clamp 20), `name = utf8.decode(buf.sublist(v+3, v+3+nameLen))`, and surfaces it (mirror how `TLV_MOOD`/origin records are surfaced — return a `TlvName` variant the scan-stream consumer routes on). Follow the existing decoded-record pattern in that file.

- [ ] **Step 5: Run the test to confirm it passes**

Run: `cd mobile-app && flutter test test/tlv_name_test.dart`
Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add mobile-app/lib/protocol/wire.dart mobile-app/lib/protocol/tlv.dart mobile-app/test/tlv_name_test.dart
git commit -m "feat(app): decode TLV_NAME + SetName/Release command builders"
```

### Task 4: Protocol docs

**Files:**
- Modify: `docs/ARCHITECTURE.md` (§4 gossip TLV table, §7 command ops)
- Modify: `docs/PROTOCOL.md`

- [ ] **Step 1: Document `TLV_NAME` + ops**

Add `TLV_NAME = 0x21 {node_id:u16, name_len:u8, name[..≤20]}` to the TLV vocabulary table; add `CMD_SET_NAME=0x0060 {len:u8, utf8[len]}` and `CMD_RELEASE=0x0061 {}` to the command-op table, noting both are WRITE_ENC + owner-only. Note the claim states and that the adv name is `BEE-<code>` (UNCLAIMED) or the operator name (CLAIMED).

- [ ] **Step 2: Commit**

```bash
git add docs/ARCHITECTURE.md docs/PROTOCOL.md
git commit -m "docs: TLV_NAME + claim/naming command ops"
```

---

## PHASE 2 — Link auth, claim, naming

### Task 5: Claim state core + host test (pure logic)

**Files:**
- Create: `firmware/src/core/claim.h`
- Create: `firmware-idf/src/core/claim.cpp` (NVS/SD IO) — but split PURE logic into `claim_core.*` so it host-tests without NVS.
- Create: `firmware/src/core/claim_core.h` / `firmware/src/core/claim_core.cpp` (pure)
- Test: `firmware/test/host/test_claim.cpp`

**Interfaces:**
- Produces (pure core):
  - `struct claim_state_t { bool claimed; uint8_t owner[7]; /*addr_type + 6*/ char code[7]; char name[21]; };`
  - `void claim_core_init(claim_state_t*, uint32_t seed);` — if `code` empty, fill 6 random digits from `seed`.
  - `bool claim_core_latch_owner(claim_state_t*, const uint8_t owner[7]);` — set owner+claimed if unclaimed; return true if newly claimed.
  - `bool claim_core_is_owner(const claim_state_t*, const uint8_t addr[7]);`
  - `void claim_core_set_name(claim_state_t*, const char* name);` — clamp 20.
  - `void claim_core_release(claim_state_t*);` — clear claimed/owner/name (keep code).

- [ ] **Step 1: Write the failing test**

Create `firmware/test/host/test_claim.cpp`:
```cpp
#include <unity.h>
#include <string.h>
#include "core/claim_core.h"

void test_init_generates_6_digit_code(void) {
  claim_state_t s = {};
  claim_core_init(&s, 12345);
  TEST_ASSERT_EQUAL_UINT8(6, strlen(s.code));
  for (int i = 0; i < 6; i++) TEST_ASSERT_TRUE(s.code[i] >= '0' && s.code[i] <= '9');
  TEST_ASSERT_FALSE(s.claimed);
}

void test_latch_owner_once(void) {
  claim_state_t s = {}; claim_core_init(&s, 1);
  uint8_t a[7] = {0,1,2,3,4,5,6};
  uint8_t b[7] = {0,9,9,9,9,9,9};
  TEST_ASSERT_TRUE(claim_core_latch_owner(&s, a));   // newly claimed
  TEST_ASSERT_TRUE(s.claimed);
  TEST_ASSERT_FALSE(claim_core_latch_owner(&s, b));  // already claimed, no change
  TEST_ASSERT_TRUE(claim_core_is_owner(&s, a));
  TEST_ASSERT_FALSE(claim_core_is_owner(&s, b));
}

void test_release_keeps_code_clears_owner(void) {
  claim_state_t s = {}; claim_core_init(&s, 2);
  char code0[7]; strcpy(code0, s.code);
  uint8_t a[7] = {0,1,2,3,4,5,6};
  claim_core_latch_owner(&s, a);
  claim_core_set_name(&s, "Buzzby");
  claim_core_release(&s);
  TEST_ASSERT_FALSE(s.claimed);
  TEST_ASSERT_EQUAL_UINT8(0, strlen(s.name));
  TEST_ASSERT_EQUAL_STRING(code0, s.code); // code survives release
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_init_generates_6_digit_code);
  RUN_TEST(test_latch_owner_once);
  RUN_TEST(test_release_keeps_code_clears_owner);
  return UNITY_END();
}
```

- [ ] **Step 2: Run it to confirm it fails**

Run: `cd firmware && pio test -e host -f test_claim`
Expected: FAIL — `claim_core.h` missing.

- [ ] **Step 3: Implement `claim_core`**

Create `firmware/src/core/claim_core.h` with the struct + declarations above. Create `firmware/src/core/claim_core.cpp`:
```cpp
#include "claim_core.h"
#include <string.h>
#include <stdio.h>

void claim_core_init(claim_state_t* s, uint32_t seed) {
  if (s->code[0] == 0) {
    uint32_t v = seed % 1000000u;
    snprintf(s->code, sizeof(s->code), "%06u", (unsigned)v);
  }
}
bool claim_core_latch_owner(claim_state_t* s, const uint8_t owner[7]) {
  if (s->claimed) return false;
  memcpy(s->owner, owner, 7);
  s->claimed = true;
  return true;
}
bool claim_core_is_owner(const claim_state_t* s, const uint8_t addr[7]) {
  return s->claimed && memcmp(s->owner, addr, 7) == 0;
}
void claim_core_set_name(claim_state_t* s, const char* name) {
  size_t n = strnlen(name, 20);
  memcpy(s->name, name, n); s->name[n] = 0;
}
void claim_core_release(claim_state_t* s) {
  s->claimed = false;
  memset(s->owner, 0, 7);
  s->name[0] = 0;
}
```

- [ ] **Step 4: Run the test to confirm it passes**

Run: `cd firmware && pio test -e host -f test_claim`
Expected: PASS (3 tests).

- [ ] **Step 5: Commit**

```bash
git add firmware/src/core/claim_core.h firmware/src/core/claim_core.cpp firmware/test/host/test_claim.cpp
git commit -m "feat(fw): pure claim state core + host tests"
```

### Task 6: Claim persistence (NVS + SD mirror + boot recovery)

**Files:**
- Create: `firmware-idf/src/core/claim.cpp` (+ `firmware/src/core/claim.h` declarations)

**Interfaces:**
- Consumes: `claim_core_*` (Task 5).
- Produces:
  - `void claim_init(void);` — load NVS (namespace `"claim"`), init code if empty, then honor SD `/RELEASE` recovery (if the file exists, call release + persist + delete the file). Loads owner/name/claimed.
  - `const claim_state_t* claim_get(void);`
  - `bool claim_latch_owner(const uint8_t owner[7]);` — latch + persist NVS + SD mirror; returns newly-claimed.
  - `void claim_set_name(const char* name);` — set + persist.
  - `void claim_release(void);` — release + persist NVS + rewrite SD mirror.

- [ ] **Step 1: Implement `claim.cpp`**

Load/save the `claim_state_t` to NVS namespace `"claim"` (blob), mirror to SD `/claim.bin` on every mutation, and in `claim_init` check for `/RELEASE` on the SD mount: if present, `claim_core_release`, persist, and `remove("/sdcard/RELEASE")`. Seed `claim_core_init` with `esp_random()`. Use the existing SD mount path used by pcap/sdq (grep `SDQ_DIR`/mount base to match). Guard all SD calls (card may be absent — NVS stays authoritative).

- [ ] **Step 2: Call `claim_init()` at startup**

In `firmware-idf/src/main.cpp`, call `claim_init()` after NVS + SD are up and before advertising starts.

- [ ] **Step 3: Build + flash + verify boot log**

Run: `cd firmware-idf && pio run -t upload --upload-port COM14`
Expected: boots; log shows a generated 6-digit code on first boot, same code on reboot (persisted).

- [ ] **Step 4: Commit**

```bash
git add firmware-idf/src/core/claim.cpp firmware/src/core/claim.h firmware-idf/src/main.cpp
git commit -m "feat(fw): claim persistence (NVS + SD mirror + /RELEASE boot recovery)"
```

### Task 7: Passkey pairing (code = PIN)

**Files:**
- Modify: `firmware-idf/src/mod_idf/ble_host.cpp:80-91` (SM config) + passkey callback
- Modify: `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` (GAP `PASSKEY_ACTION` handling)

**Interfaces:**
- Consumes: `claim_get()->code`.

- [ ] **Step 1: Switch SM to MITM display**

In `ble_host.cpp`, set `ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY; ble_hs_cfg.sm_mitm = 1;` (keep `sm_sc=1`, `sm_bonding=1`, key dist unchanged).

- [ ] **Step 2: Handle the passkey display action**

In `ble_bridge_idf.cpp` `gap_event`, add:
```cpp
case BLE_GAP_EVENT_PASSKEY_ACTION: {
  if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
    struct ble_sm_io io = {};
    io.action = BLE_SM_IOACT_DISP;
    io.passkey = (uint32_t)atoi(claim_get()->code);   // inject our code as the passkey
    ble_sm_inject_io(event->passkey.conn_handle, &io);
  }
  return 0;
}
```

- [ ] **Step 3: Build + flash + verify pairing prompts for the code**

Run: `cd firmware-idf && pio run -t upload --upload-port COM14`
Manual: from the tablet, connect → the OS PIN dialog appears → entering the advertised 6-digit code bonds; a wrong code fails. (Cannot unit-test; on-device only.)

- [ ] **Step 4: Commit**

```bash
git add firmware-idf/src/mod_idf/ble_host.cpp firmware-idf/src/mod_idf/ble_bridge_idf.cpp
git commit -m "feat(fw): MITM passkey pairing — code is the BLE PIN"
```

### Task 8: Advertising name from state + claim latch + owner exclusivity

**Files:**
- Modify: `firmware-idf/src/mod_idf/ble_host.cpp:96-102` (name builder)
- Modify: `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` (`start_advertising`, connect + enc-change handlers)

- [ ] **Step 1: Name reflects claim state**

Replace the fixed `BEE-%02X%02X%02X` name build so the GAP name is `claim_get()->name` when `claimed`, else `BEE-<code>`. Re-derive on `start_advertising()`.

- [ ] **Step 2: Latch owner on pairing complete**

In `ble_bridge_idf.cpp`, on `BLE_GAP_EVENT_ENC_CHANGE` with `status==0`: resolve the peer identity address (`ble_gap_conn_find` → `desc.peer_id_addr` = type + 6 bytes → pack into `uint8_t[7]`), then `claim_latch_owner(addr)`.

- [ ] **Step 3: Enforce owner-only on connect**

On `BLE_GAP_EVENT_CONNECT` (status 0): if `claim_get()->claimed` and the peer identity addr is not owner, `ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM)`. (For RPA peers pre-encryption, also re-check on `ENC_CHANGE` once the identity resolves, and terminate there if non-owner.)

- [ ] **Step 4: Build + flash + verify**

Manual: pair phone A (becomes owner, name still `BEE-<code>` until Task 10 sets it); phone B connecting is dropped immediately.

- [ ] **Step 5: Commit**

```bash
git add firmware-idf/src/mod_idf/ble_host.cpp firmware-idf/src/mod_idf/ble_bridge_idf.cpp
git commit -m "feat(fw): adv name from claim state + owner latch + exclusivity"
```

### Task 9: `CMD_SET_NAME` + `CMD_RELEASE` handlers (firmware)

**Files:**
- Modify: `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` (`A_COMMAND` write switch, ~line 508)

- [ ] **Step 1: Handle the two ops (owner-gated by WRITE_ENC bond)**

In the `A_COMMAND` handler, before the generic bus publish:
```cpp
if (op == CMD_SET_NAME) {
  uint8_t nl = (vlen >= 3) ? v[2] : 0; if (nl > 20) nl = 20;
  if (3 + nl > vlen) return 0;
  char nm[21]; memcpy(nm, v + 3, nl); nm[nl] = 0;
  claim_set_name(nm);
  start_advertising();          // GAP name now the new name
  s_name_dirty = true;          // Phase 3 broadcaster picks this up
  return 0;
}
if (op == CMD_RELEASE) {
  struct ble_gap_conn_desc d;
  if (ble_gap_conn_find(conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
  claim_release();
  start_advertising();          // back to BEE-<code>
  return 0;
}
```
(WRITE_ENC already guarantees the writer is the bonded owner; no extra check needed.)

- [ ] **Step 2: Build + flash + verify**

Manual: as the owner, write SetName → adv name changes; write Release → reverts to `BEE-<code>`, bond dropped, re-pairing possible.

- [ ] **Step 3: Commit**

```bash
git add firmware-idf/src/mod_idf/ble_bridge_idf.cpp
git commit -m "feat(fw): CMD_SET_NAME + CMD_RELEASE handlers"
```

### Task 10: App — wordlist picker + test

**Files:**
- Create: `mobile-app/lib/bee_names.dart`
- Test: `mobile-app/test/bee_names_test.dart`

**Interfaces:**
- Produces: `String pickBeeName(Set<String> taken, {Random? rng})` — returns a name from the list not in `taken`; if all taken, appends a numeric suffix.

- [ ] **Step 1: Write the failing test**

Create `mobile-app/test/bee_names_test.dart`:
```dart
import 'dart:math';
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/bee_names.dart';

void main() {
  test('picks a name not already taken', () {
    final taken = {'Buzzby'};
    final n = pickBeeName(taken, rng: Random(1));
    expect(taken.contains(n), isFalse);
    expect(n.isNotEmpty, isTrue);
  });

  test('deterministic with a seeded rng', () {
    expect(pickBeeName({}, rng: Random(42)), pickBeeName({}, rng: Random(42)));
  });
}
```

- [ ] **Step 2: Run it to confirm it fails**

Run: `cd mobile-app && flutter test test/bee_names_test.dart`
Expected: FAIL — `bee_names.dart` missing.

- [ ] **Step 3: Implement**

Create `mobile-app/lib/bee_names.dart`:
```dart
import 'dart:math';

const List<String> kBeeNames = [
  'Buzzby', 'Stinger', 'Dronefang', 'Waxwing', 'Combsworth', 'Queenie',
  'Nectar', 'Pollen', 'Hivemind', 'Beezle', 'Honeycomb', 'Apis', 'Drizzle',
  'Buzzsaw', 'Vespa', 'Royal', 'Swarmy', 'Bumble', 'Zzzip', 'Beacon',
  'Wax', 'Comb', 'Sable', 'Amber', 'Goldie', 'Wintermute', 'Sable', 'Jetstream',
  // ...extend to ~60; keep them BEE/tactical-flavored, ≤20 bytes each
];

String pickBeeName(Set<String> taken, {Random? rng}) {
  final r = rng ?? Random();
  final free = kBeeNames.where((n) => !taken.contains(n)).toList();
  if (free.isNotEmpty) return free[r.nextInt(free.length)];
  return '${kBeeNames[r.nextInt(kBeeNames.length)]}-${r.nextInt(99) + 1}';
}
```

- [ ] **Step 4: Run the test to confirm it passes**

Run: `cd mobile-app && flutter test test/bee_names_test.dart`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add mobile-app/lib/bee_names.dart mobile-app/test/bee_names_test.dart
git commit -m "feat(app): BEE-themed name wordlist + collision-avoiding picker"
```

### Task 11: App — claim/bond flow, SetName, Release, error states

**Files:**
- Modify: `mobile-app/lib/services/ble_service.dart` (bond/claim, `setName`, `releaseBee`, claimed/owner tracking)
- Modify: `mobile-app/lib/main.dart` (scan-row claimed vs `BEE-<code>`, claim flow, rename→SetName, Release button, "claimed by another" error)

**Interfaces:**
- Consumes: `buildSetName` (Task 3), `pickBeeName` (Task 10), `BeeCommand.release` (Task 3).
- Produces: `Future<void> setName(String name)` (writes `buildSetName` to the Command char); `Future<void> releaseBee()` (writes `BeeCommand.release`, then `removeBond`, forgets device); connection-rejected surfaced as a state the UI shows.

- [ ] **Step 1: Implement the service methods**

In `ble_service.dart`: after a successful connect+bond of an unclaimed BEE, if the BEE has no name yet, call `setName(pickBeeName(knownNames))`. `setName` writes `buildSetName(name)` to `BeeGatt.chrCommand`. `releaseBee` writes `buildCommand`-style `BeeCommand.release` (op-only), then `device.removeBond()` (Android) and drops local state. Detect the immediate disconnect of a non-owner connect and expose it (e.g. `lastConnectError = 'claimed'`).

- [ ] **Step 2: Wire the UI**

In `main.dart`: scan rows show the BEE's advertised name as-is (already do — `BEE-<code>` or the operator name resolves via the Control-UUID match). On connecting to a claimed-by-another BEE, show a snackbar/inline "Claimed by another device — release it there or use the SD recovery." Route the existing rename control through `setName`. Add a "Release BEE" action in the connected/settings surface calling `releaseBee`.

- [ ] **Step 3: Analyze + build + install**

Run: `cd mobile-app && flutter analyze && flutter build apk --release`
Then `adb -s R32T400C1QX install -r build/app/outputs/flutter-apk/app-release.apk`.

- [ ] **Step 4: Manual verify**

Pair (enter code in OS dialog) → BEE auto-named `Buzzby` and advertises it; rename works and persists across reconnect; Release reverts to `BEE-<code>`; second phone shows the claimed message.

- [ ] **Step 5: Commit**

```bash
git add mobile-app/lib/services/ble_service.dart mobile-app/lib/main.dart
git commit -m "feat(app): claim flow — auto-name on bond, rename, release, claimed-by-other error"
```

---

## PHASE 3 — Swarm name propagation

### Task 12: Firmware emits self `TLV_NAME` + relays peer names to the app

**Files:**
- Modify: `firmware/src/mod/gossip/gossip.cpp` (emit self `TLV_NAME` periodically + on change)
- Modify: `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` (subscribe `TOPIC_NAME`; `add_name()` into the scan stream with origin marker; publish received peer `TLV_NAME` onto the bus)

- [ ] **Step 1: Emit self name over gossip**

When `claimed` and named, gossip queues a `TLV_NAME(self_node_id, name)` on change (`s_name_dirty`) and on a slow cadence (e.g. every 30 s), alongside the existing presence/vpet emission. Mirror `queue_local_vpet` with a `queue_local_name` using `tlv_encode_name`.

- [ ] **Step 2: Relay peer names to the app**

On gossip RX of a `TLV_NAME` record (decode already yields `is_name`), publish `TOPIC_NAME` with `{node_id, name}`. In `ble_bridge_idf.cpp`, subscribe `TOPIC_NAME`; on receipt, `ensure_origin(node_id)` + emit the `TLV_NAME` bytes into the scan-stream chunk via a new `add_name(origin, name)` (mirror `add_vpet`). Also cache it for resync replay.

- [ ] **Step 3: Build + flash (two units if available)**

Run: `cd firmware-idf && pio run -t upload --upload-port COM14`
Expected: with a second BEE present, its name rides gossip to the connected app.

- [ ] **Step 4: Commit**

```bash
git add firmware/src/mod/gossip/gossip.cpp firmware-idf/src/mod_idf/ble_bridge_idf.cpp
git commit -m "feat(fw): emit + relay TLV_NAME across the swarm"
```

### Task 13: App stores + displays peer names

**Files:**
- Modify: `mobile-app/lib/services/ble_service.dart` (store name on `PeerState` by `originId` from decoded `TLV_NAME`)
- Modify: `mobile-app/lib/main.dart` (SWARM view shows peer names)

- [ ] **Step 1: Store peer name**

When the scan-stream decoder yields a `TlvName(nodeId, name)`, set `peers[nodeId].name = name` (add a `String? name` to `PeerState`).

- [ ] **Step 2: Show it in SWARM**

In the SWARM view, label each peer node with its `name` when present (fall back to the short id).

- [ ] **Step 3: Analyze + build + install + verify**

Run: `cd mobile-app && flutter analyze && flutter build apk --release && adb -s R32T400C1QX install -r build/app/outputs/flutter-apk/app-release.apk`
Manual: a second named BEE shows its name in the SWARM view.

- [ ] **Step 4: Commit**

```bash
git add mobile-app/lib/services/ble_service.dart mobile-app/lib/main.dart
git commit -m "feat(app): display swarm peer names from TLV_NAME"
```

---

## Self-Review (against the spec)

- **Two-state model / adv name** → Tasks 6, 8. ✓
- **Code = passkey, generated once, persisted** → Tasks 5, 6, 7. ✓
- **Claim latch + owner exclusivity** → Tasks 5, 8. ✓
- **SetName (assign + rename), swarm-visible** → Tasks 9, 11, 12, 13. ✓
- **Release (app) + SD /RELEASE recovery** → Tasks 6, 9, 11. ✓
- **TLV_NAME wire record + docs** → Tasks 1, 3, 4, 12, 13. ✓
- **App wordlist, auto-name on bond, error states** → Tasks 10, 11. ✓
- **Testing:** host tests (Tasks 1, 5), Dart tests (Tasks 3, 10), on-device manual matrix (Tasks 7–13). ✓
- **Security review** — run security-reviewer after Phase 2 and again after Phase 3 (owner enforcement, WRITE_ENC gating, SD-marker-not-over-air, no transmit capability). Added as a standing gate below.

**Known plan risks:**
- Passkey pairing UX with flutter_blue_plus/Android is on-device-only and may need iteration (OS dialog handling).
- `tlv.dart` decode surfacing (Task 3 Step 4) and the scan-stream routing (Task 13 Step 1) must follow the file's existing decoded-record pattern — confirm the exact variant type when implementing.
- Bonded owner-address vs RPA: enforce on `ENC_CHANGE` (resolved identity), not just `CONNECT`.

## Standing gate
After Phase 2 and after Phase 3, run the **security-reviewer** agent over the diff before merging.
