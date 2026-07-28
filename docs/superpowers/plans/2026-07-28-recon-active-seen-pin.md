# RECON Active/Seen/Pin/Clear Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Split the RECON WiFi + BLE lists into Pinned / Active / Seen sections with last-seen timestamps, a per-tab Clear, and phone-local pins, backed by an age/active wire field and the bridge's existing snapshot-on-connect cache.

**Architecture:** The firmware serializes a derived `age_s` + `active` (from the observation's `ts_ms`) on the two RECON TLV records, plus the BLE advertised name. The bridge's replay cache — already a full snapshot-on-connect, bus-bypassing — is split per kind (AP 2048 / BLE 512 / misc 512) so history survives reconnect. Two new command ops clear the caches + module dedup tables. The app decodes the new fields, tracks wall-clock last-seen, persists pins in `shared_preferences`, and renders three sections per tab.

**Tech Stack:** ESP-IDF C++ (firmware/, firmware-idf/), Flutter/Dart (mobile-app/). Shared TLV serializer `proto/tlv.*` ↔ `protocol/tlv.dart`.

## Global Constraints

- Wire is little-endian; `proto/tlv.*` is authoritative, `protocol/tlv.dart` mirrors it byte-for-byte; drift is a failing test.
- `bee_observation_t` is `static_assert(sizeof <= 52)`; its union arm must stay ≤ 33 bytes (largest arm is `wifi_ap.ssid[33]`).
- All wire additions are **trailing** fields; a decoder stopping at the old length must still parse (defaults `age_s=0, active=1, name=null`).
- `now_ms == 0` passed to `tlv_encode_obs` means "no age" → encode `age_s=0, active=1`.
- `ACTIVE_TTL_S` default 90; `CACHE_AP_CAP` 2048, `CACHE_BLE_CAP` 512, `CACHE_MISC_CAP` 512.
- Command ops: `CMD_CLEAR_APS = 0x0050`, `CMD_CLEAR_BLE = 0x0051` (do not reuse retired 0x0020/0x0040/0x0041).
- `firmware-idf/` is the active build; `ble_scan`/`ble_bridge` are forked under `firmware-idf/src/mod_idf/`; `wifi_enum`, `proto/tlv.*`, `core/evt.h` are shared under `firmware/src/`. `gossip.cpp` is shared and also calls `tlv_encode_obs`.
- Build firmware from PowerShell via the `C:\bee` junction (`Set-Location 'C:\bee\firmware-idf'; pio run`). Host serializer tests run under `firmware/test/host/`.

---

## Phase 1 — Wire contract (protocol-guardian)

### Task 1: Extend `bee_observation_t.ble` with an advertised name

**Files:**
- Modify: `firmware/src/core/evt.h:67`

- [ ] **Step 1: Add the name field to the BLE union arm**

In `firmware/src/core/evt.h`, replace the ble arm:

```c
    struct { uint16_t appearance; }           ble;
```
with:
```c
    struct { uint16_t appearance; char name[30]; } ble;  // name: NUL-term, ≤29 chars (arm ≤33)
```

- [ ] **Step 2: Verify the size assertion still holds**

Confirm the two `static_assert`s (`bee_observation_t <= 52`, `evt_t <= 64`) are unchanged. The ble arm is now 32 B ≤ the 33 B ssid arm, so `sizeof(bee_observation_t)` is unchanged. A firmware compile in Task 6 confirms; no separate build here.

- [ ] **Step 3: Commit**

```bash
git add firmware/src/core/evt.h
git commit -m "feat(proto): add advertised-name field to BLE observation arm"
```

### Task 2: Add `now_ms` + age/active/name to the shared TLV serializer

**Files:**
- Modify: `firmware/src/proto/tlv.h:35`
- Modify: `firmware/src/proto/tlv.cpp:15-39` (encode), `:85-104` (decode), `:14-31` (type doc)
- Modify (callers): `firmware-idf/src/mod_idf/ble_bridge_idf.cpp:172-173`, `firmware/src/mod/gossip/gossip.cpp:130`, `firmware/test/host/test_persist.cpp:99`
- Test: `firmware/test/host/test_tlv_recon.cpp` (create)

- [ ] **Step 1: Write the failing host test**

Create `firmware/test/host/test_tlv_recon.cpp` (mirror the style of `test_persist.cpp`):

```cpp
#include "proto/tlv.h"
#include <cassert>
#include <cstring>
#include <cstdio>

static void test_ap_age_active() {
  bee_observation_t o; memset(&o, 0, sizeof(o));
  o.kind = OBS_WIFI_AP; o.rssi = -40; o.channel = 6; o.flags = OBSF_ENCRYPTED;
  strcpy(o.wifi_ap.ssid, "netgear"); o.ts_ms = 1000;
  uint8_t buf[64];
  uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf), /*now_ms=*/61000); // 60 s old
  assert(n > 0);
  // len byte = 6+1+1+1+1+7 (ssid) + 2 (age) + 1 (active) = 20
  assert(buf[0] == TLV_AP && buf[1] == 20);
  const uint8_t* v = buf + 2;
  uint16_t age = v[17] | (v[18] << 8);
  assert(age == 60);
  assert(v[19] == 1); // 60 s < ACTIVE_TTL_S (90) → active
}

static void test_ble_name_and_active() {
  bee_observation_t o; memset(&o, 0, sizeof(o));
  o.kind = OBS_BLE_DEV; o.rssi = -55; o.ble.appearance = 0x0241;
  strcpy(o.ble.name, "HC-05"); o.ts_ms = 5000;
  uint8_t buf[64];
  uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf), /*now_ms=*/5000); // age 0 → active
  assert(buf[0] == TLV_BLE);
  const uint8_t* v = buf + 2;
  assert(v[9] == 5);                       // name_len
  assert(memcmp(v + 10, "HC-05", 5) == 0);
  uint16_t age = v[15] | (v[16] << 8);
  assert(age == 0 && v[17] == 1);          // active
  bee_observation_t r; bool produced;
  uint16_t c = tlv_decode_obs(buf, n, &r, &produced);
  assert(produced && c == n && r.kind == OBS_BLE_DEV && r.rssi == -55);
}

static void test_now0_sentinel() {
  bee_observation_t o; memset(&o, 0, sizeof(o));
  o.kind = OBS_WIFI_AP; o.ts_ms = 1000;
  uint8_t buf[64];
  uint16_t n = tlv_encode_obs(&o, buf, sizeof(buf), /*now_ms=*/0);
  const uint8_t* v = buf + 2;
  // ssid_len 0 → age at v[6+1+1+1+1]=v[10]
  uint16_t age = v[10] | (v[11] << 8);
  assert(age == 0 && v[12] == 1);
  (void)n;
}

int main() {
  test_ap_age_active(); test_ble_name_and_active(); test_now0_sentinel();
  printf("test_tlv_recon OK\n"); return 0;
}
```

- [ ] **Step 2: Run it, verify it fails to compile**

Run the host test build for this file (per the `firmware/test/host` runner — same command the existing `test_persist` uses). Expected: compile error, `tlv_encode_obs` takes 3 args not 4.

- [ ] **Step 3: Change the signature in the header**

`firmware/src/proto/tlv.h:35`:
```c
uint16_t tlv_encode_obs(const bee_observation_t* o, uint8_t* buf, uint16_t cap,
                        uint32_t now_ms);
```
Update the doc comment above it to note `now_ms==0 ⇒ age_s=0, active=1`.

- [ ] **Step 4: Implement encode age/active/name in `tlv.cpp`**

At top of `firmware/src/proto/tlv.cpp` add the TTL + helper:
```c
#define ACTIVE_TTL_S 90
static uint8_t put_age(uint8_t* v, uint8_t n, uint32_t ts_ms, uint32_t now_ms) {
  uint32_t age = 0;
  if (now_ms != 0 && now_ms >= ts_ms) age = (now_ms - ts_ms) / 1000;
  if (age > 65535u) age = 65535u;
  uint8_t active = (now_ms == 0) ? 1 : (age < ACTIVE_TTL_S ? 1 : 0);
  v[n++] = (uint8_t)(age & 0xFF);
  v[n++] = (uint8_t)(age >> 8);
  v[n++] = active;
  return n;
}
```

Change the signature line to accept `uint32_t now_ms`. In `case OBS_WIFI_AP`, after the ssid copy and before `return put(...)`:
```c
      n = put_age(v, n, o->ts_ms, now_ms);
      return put(buf, cap, TLV_AP, v, n);
```
In `case OBS_BLE_DEV`, replace the body with:
```c
      memcpy(v, o->mac, 6); n = 6;
      v[n++] = (uint8_t)o->rssi;
      v[n++] = o->ble.appearance & 0xFF;
      v[n++] = o->ble.appearance >> 8;
      uint8_t nl = (uint8_t)strnlen(o->ble.name, 29);
      v[n++] = nl; memcpy(v + n, o->ble.name, nl); n += nl;
      n = put_age(v, n, o->ts_ms, now_ms);
      return put(buf, cap, TLV_BLE, v, n);
```
(The scratch `uint8_t v[48]` still fits: AP ≤ 45, BLE ≤ 42.)

- [ ] **Step 5: Update the type-doc comments in `tlv.h`**

`TLV_AP` and `TLV_BLE` comments (tlv.h:14,16) — append the new trailing fields:
```
  TLV_AP   = 0x01,  // mac[6] rssi ch flags ssid_len ssid[..] age_s(u16) active(u8)
  TLV_BLE  = 0x03,  // mac[6] rssi appearance(u16) name_len name[..] age_s(u16) active(u8)
```

- [ ] **Step 6: Update the three callers**

- `firmware-idf/src/mod_idf/ble_bridge_idf.cpp:172-173` — both `tlv_encode_obs(o, s_payload + s_plen, room - s_plen)` calls become `tlv_encode_obs(o, s_payload + s_plen, room - s_plen, now_ms())`.
- `firmware/src/mod/gossip/gossip.cpp:130` — `tlv_encode_obs(o, rec, sizeof(rec))` → `tlv_encode_obs(o, rec, sizeof(rec), 0)`.
- `firmware/test/host/test_persist.cpp:99` — add `, 0` to the call.

- [ ] **Step 7: Run the host tests, verify pass**

Run `test_tlv_recon` and `test_persist`. Expected: both `OK`. (Firmware target build happens in Phase 2.)

- [ ] **Step 8: Commit**

```bash
git add firmware/src/proto/tlv.h firmware/src/proto/tlv.cpp \
        firmware-idf/src/mod_idf/ble_bridge_idf.cpp firmware/src/mod/gossip/gossip.cpp \
        firmware/test/host/test_persist.cpp firmware/test/host/test_tlv_recon.cpp
git commit -m "feat(proto): serialize age_s/active + BLE name on TLV_AP/TLV_BLE"
```

### Task 3: Add `CMD_CLEAR_APS` / `CMD_CLEAR_BLE` command ops

**Files:**
- Modify: `firmware/src/core/evt.h:87-91`
- Modify: `mobile-app/lib/protocol/wire.dart:12-19`

- [ ] **Step 1: Add the ops to the firmware enum**

`firmware/src/core/evt.h` `command_op_t`, after `CMD_NETSCAN_STOP`:
```c
  CMD_CLEAR_APS     = 0x0050,   // wipe WiFi history (bridge AP cache + wifi_enum table)
  CMD_CLEAR_BLE     = 0x0051,   // wipe BLE history (bridge BLE cache + ble_scan table)
```

- [ ] **Step 2: Add them to the Dart enum**

`mobile-app/lib/protocol/wire.dart` `BeeCommand`:
```dart
  netscanStop(0x0031),
  clearAps(0x0050),
  clearBle(0x0051);
```

- [ ] **Step 3: Commit**

```bash
git add firmware/src/core/evt.h mobile-app/lib/protocol/wire.dart
git commit -m "feat(proto): add CMD_CLEAR_APS/CMD_CLEAR_BLE command ops"
```

### Task 4: Mirror the wire changes in the Dart decoder + model

**Files:**
- Modify: `mobile-app/lib/models/observation.dart:37-81`
- Modify: `mobile-app/lib/protocol/tlv.dart:57-96`
- Test: `mobile-app/test/protocol_test.dart` (add cases; or a new `test/tlv_recon_test.dart`)

- [ ] **Step 1: Write failing decoder tests**

Add to `mobile-app/test/protocol_test.dart` (or create `test/tlv_recon_test.dart`):

```dart
test('TLV_AP decodes trailing age_s + active', () {
  // mac(6) rssi ch flags ssid_len 'wifi'(4) age=120(LE) active=0
  final v = <int>[1, 2, 3, 4, 5, 6, (-40) & 0xFF, 6, 0x02, 4, 119,105,102,105, 120,0, 0];
  final buf = Uint8List.fromList([0x01, v.length, ...v]);
  final r = decodeTlv(buf, 0);
  expect(r.obs!.ssid, 'wifi');
  expect(r.obs!.ageSeconds, 120);
  expect(r.obs!.active, false);
});

test('TLV_AP without trailing bytes defaults active/age', () {
  final v = <int>[1,2,3,4,5,6, (-40)&0xFF, 6, 0x02, 4, 119,105,102,105];
  final buf = Uint8List.fromList([0x01, v.length, ...v]);
  final r = decodeTlv(buf, 0);
  expect(r.obs!.ageSeconds, 0);
  expect(r.obs!.active, true);
});

test('TLV_BLE decodes name + age + active', () {
  // mac(6) rssi appearance(2) name_len 'HC-05'(5) age=0 active=1
  final v = <int>[10,11,12,13,14,15, (-55)&0xFF, 0x41,0x02, 5, 72,67,45,48,53, 0,0, 1];
  final buf = Uint8List.fromList([0x03, v.length, ...v]);
  final r = decodeTlv(buf, 0);
  expect(r.obs!.name, 'HC-05');
  expect(r.obs!.active, true);
});
```

- [ ] **Step 2: Run, verify failure**

Run: `cd mobile-app && flutter test test/protocol_test.dart`
Expected: FAIL — `ageSeconds`/`active`/`name` not defined on `Observation`.

- [ ] **Step 3: Add the fields to `Observation`**

In `mobile-app/lib/models/observation.dart`, add to the field list + constructor:
```dart
  final int ageSeconds; // seconds since last seen (0 when absent/live)
  final bool active;    // firmware presence verdict (true when absent)
  final String? name;   // bleDev advertised name (null/empty when none)
```
Constructor params: `this.ageSeconds = 0, this.active = true, this.name,`.

- [ ] **Step 4: Decode the trailing fields in `tlv.dart`**

In `TlvType.ap` case, after computing `ssid`, before the `return`:
```dart
      final hasAge = 10 + sl + 3 <= len;
      final ageBase = v + 10 + sl;
      final ageSeconds = hasAge ? (buf[ageBase] | (buf[ageBase + 1] << 8)) : 0;
      final active = hasAge ? buf[ageBase + 2] != 0 : true;
```
and pass `ageSeconds: ageSeconds, active: active,` into the `Observation`.

In `TlvType.ble` case, replace the body to read name + age:
```dart
      if (len < 9) return TlvRecord(total);
      final rssi = _i8(buf[v + 6]);
      final appearance = _u16(buf, v + 7);
      var off2 = 9;
      String? name;
      if (off2 < len) {
        final nl = buf[v + off2]; off2 += 1;
        if (off2 + nl <= len) {
          name = String.fromCharCodes(buf, v + off2, v + off2 + nl);
          off2 += nl;
        }
      }
      final hasAge = off2 + 3 <= len;
      final ageSeconds = hasAge ? (buf[v + off2] | (buf[v + off2 + 1] << 8)) : 0;
      final active = hasAge ? buf[v + off2 + 2] != 0 : true;
      return TlvRecord(total, obs: Observation(
        kind: ObsKind.bleDev, mac: mac6(), rssi: rssi, appearance: appearance,
        name: (name?.isEmpty ?? true) ? null : name,
        ageSeconds: ageSeconds, active: active, originId: origin));
```

- [ ] **Step 5: Run tests, verify pass**

Run: `cd mobile-app && flutter test test/protocol_test.dart`
Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add mobile-app/lib/models/observation.dart mobile-app/lib/protocol/tlv.dart mobile-app/test/
git commit -m "feat(app): decode age_s/active + BLE name from scan stream"
```

### Task 5: Sync the contract docs

**Files:**
- Modify: `firmware/README.md` (Command char table ~line 129; ScanStream notes)

Note: `docs/ARCHITECTURE.md` and `docs/PROTOCOL.md` were deleted from the tree in a prior doc restructure — do **not** recreate them. `firmware/README.md` is the surviving authoritative C2 surface doc; update only it.

- [ ] **Step 1: Update the README**

Add `CMD_CLEAR_APS 0x0050` / `CMD_CLEAR_BLE 0x0051` to the `firmware/README.md` Command characteristic table. In the ScanStream / TLV notes there, document that `TLV_AP` and `TLV_BLE` now carry trailing `age_s(u16) active(u8)` (and `TLV_BLE` a `name_len name[..]`), that these are forward-compatible trailing fields (a decoder stopping early defaults `age_s=0, active=1, name=∅`), and the `now_ms==0` encoder sentinel.

- [ ] **Step 2: Commit**

```bash
git add firmware/README.md
git commit -m "docs(proto): document age/active/name wire fields + clear ops"
```

---

## Phase 2 — Firmware (firmware-engineer)

### Task 6: Split the bridge replay cache per kind

**Files:**
- Modify: `firmware-idf/src/mod_idf/ble_bridge_idf.cpp:86-115` (cache defs + `cache_put`), `:809-821` (resync loop), `:834-835` (alloc)

**Interfaces:**
- Consumes: `bee_observation_t` (evt.h), `add_obs` (existing).
- Produces: three caches replayed on connect; `s_cache_ap`/`s_cache_ble`/`s_cache_misc` internal.

- [ ] **Step 1: Replace the single cache with three**

Replace the `#define CACHE_CAP 512` + `s_cache` declaration block:
```c
#define CACHE_AP_CAP   2048
#define CACHE_BLE_CAP  512
#define CACHE_MISC_CAP 512
static cache_ent_t* s_cache_ap;
static cache_ent_t* s_cache_ble;
static cache_ent_t* s_cache_misc;
```

- [ ] **Step 2: Route `cache_put` by kind**

Rewrite `cache_put` to pick the table + its cap:
```c
static void cache_into(cache_ent_t* tab, uint32_t cap, uint16_t origin, const bee_observation_t* o) {
  if (!tab) return;
  uint32_t start = obs_hash(origin, o) & (cap - 1);
  for (uint32_t i = 0; i < cap; i++) {
    cache_ent_t* e = &tab[(start + i) & (cap - 1)];
    if (!e->used)               { e->used = true; e->origin = origin; e->obs = *o; return; }
    if (obs_same(e, origin, o)) { e->obs = *o; return; }
  }
}
static void cache_put(uint16_t origin, const bee_observation_t* o) {
  switch (o->kind) {
    case OBS_WIFI_AP: case OBS_WIFI_STA: cache_into(s_cache_ap,  CACHE_AP_CAP,  origin, o); break;
    case OBS_BLE_DEV:                    cache_into(s_cache_ble, CACHE_BLE_CAP, origin, o); break;
    default:                             cache_into(s_cache_misc, CACHE_MISC_CAP, origin, o); break;
  }
}
```
(`obs_hash`/`obs_same`/`cache_ent_t` are unchanged. Each cap must stay a power of two — 2048/512/512 are.)

- [ ] **Step 3: Replay all three caches on resync**

Replace the resync body (`:809-821`) so it walks the three tables in sequence. Introduce a small helper and a cursor that spans them:
```c
struct cache_view { cache_ent_t* tab; uint32_t cap; };
static void resync_step(void) {
  const cache_view views[3] = {
    { s_cache_ap, CACHE_AP_CAP }, { s_cache_ble, CACHE_BLE_CAP }, { s_cache_misc, CACHE_MISC_CAP },
  };
  uint32_t emitted = 0, base = 0;
  for (int vi = 0; vi < 3; vi++) {
    cache_ent_t* tab = views[vi].tab; uint32_t cap = views[vi].cap;
    if (s_resync_cur < base + cap) {
      uint32_t local = s_resync_cur - base;
      while (local < cap && emitted < 48) {
        cache_ent_t* c = tab ? &tab[local] : nullptr;
        if (c && c->used) { add_obs(c->origin, &c->obs); emitted++; s_resync_total++; }
        local++; s_resync_cur++;
      }
      if (emitted >= 48) { flush_chunk(); return; }
    }
    base += cap;
  }
  flush_chunk();
  if (s_resync_cur >= CACHE_AP_CAP + CACHE_BLE_CAP + CACHE_MISC_CAP) {
    s_resync = false;
    ESP_LOGI(TAG, "resync replay complete: %u obs (mtu=%u)", s_resync_total, s_conn_mtu);
    s_resync_total = 0;
  }
}
```
Replace the inline `if (s_resync && s_connected && s_cache) { ... }` block with `if (s_resync && s_connected) resync_step();`. Update the earlier guard that referenced `s_cache` accordingly.

- [ ] **Step 4: Allocate the three caches in `ble_init`**

Replace the single `s_cache = heap_caps_calloc(...)` with three allocs (all `MALLOC_CAP_SPIRAM`), logging a warning per table on failure but not aborting init:
```c
  s_cache_ap   = (cache_ent_t*)heap_caps_calloc(CACHE_AP_CAP,   sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  s_cache_ble  = (cache_ent_t*)heap_caps_calloc(CACHE_BLE_CAP,  sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  s_cache_misc = (cache_ent_t*)heap_caps_calloc(CACHE_MISC_CAP, sizeof(cache_ent_t), MALLOC_CAP_SPIRAM);
  if (!s_cache_ap || !s_cache_ble || !s_cache_misc) ESP_LOGW(TAG, "a replay cache alloc failed — partial late-connect replay");
```

- [ ] **Step 5: Build the firmware**

Run (PowerShell): `Set-Location 'C:\bee\firmware-idf'; pio run`
Expected: build succeeds. (No serial monitor — see memory: opening COM14 resets the BEE.)

- [ ] **Step 6: Commit**

```bash
git add firmware-idf/src/mod_idf/ble_bridge_idf.cpp
git commit -m "feat(fw): split bridge replay cache into per-kind AP/BLE/misc tables"
```

### Task 7: Capture BLE advertised name + add `ble_scan_request_clear()`

**Files:**
- Create: `firmware-idf/src/mod_idf/ble_scan.h`
- Modify: `firmware-idf/src/mod_idf/ble_scan_idf.cpp:143-166` (handle_report), module top (flag)

- [ ] **Step 1: Create the public header**

`firmware-idf/src/mod_idf/ble_scan.h`:
```c
#pragma once
// Request the BLE dedup table be flushed on ble_scan's own task (advert-driven).
void ble_scan_request_clear(void);
```

- [ ] **Step 2: Add the clear flag + handling**

In `ble_scan_idf.cpp`, add near the file-scope statics:
```c
static volatile bool s_clear_req;
void ble_scan_request_clear(void) { s_clear_req = true; }
```
At the top of `handle_report` (before `s_seen++;`):
```c
  if (s_clear_req) { if (s_tab) memset(s_tab, 0, sizeof(dev_ent_t) * DEV_CAP); s_clear_req = false; }
```
Add `#include "mod_idf/ble_scan.h"` to the file's includes.

- [ ] **Step 3: Populate the advertised name into the published obs**

In `handle_report`, after `o.ble.appearance = ...;` add:
```c
  if (f.name && f.name_len) {
    uint8_t nl = f.name_len > 29 ? 29 : f.name_len;
    memcpy(o.ble.name, f.name, nl); o.ble.name[nl] = 0;
  }
```
(`o` is zero-initialized, so `name` is empty when the advert has none.)

- [ ] **Step 4: Build**

Run: `Set-Location 'C:\bee\firmware-idf'; pio run` — expect success.

- [ ] **Step 5: Commit**

```bash
git add firmware-idf/src/mod_idf/ble_scan.h firmware-idf/src/mod_idf/ble_scan_idf.cpp
git commit -m "feat(fw): capture BLE advertised name + ble_scan_request_clear()"
```

### Task 8: Add `wifi_enum_request_clear()` with a timed drain loop

**Files:**
- Create: `firmware/src/mod/wifi_enum/wifi_enum.h`
- Modify: `firmware/src/mod/wifi_enum/wifi_enum.cpp:300-317` (enum_task), module top (flag)

- [ ] **Step 1: Create the public header**

`firmware/src/mod/wifi_enum/wifi_enum.h`:
```c
#pragma once
// Request the AP dedup table be flushed on wifi_enum's own task (honoured within ~250 ms).
void wifi_enum_request_clear(void);
```

- [ ] **Step 2: Add the flag + drain-loop handling**

Add near the statics:
```c
static volatile bool s_clear_req;
void wifi_enum_request_clear(void) { s_clear_req = true; }
```
Add `#include "mod/wifi_enum/wifi_enum.h"`. Rewrite the `enum_task` loop so it wakes periodically and honours the flag:
```c
static void enum_task(void*) {
  QueueHandle_t q = rx_ring();
  rx_frame_t f;
  for (;;) {
    if (s_clear_req) {
      if (s_tab) memset(s_tab, 0, sizeof(ap_ent_t) * AP_CAP);
      s_ap_count = 0; s_clear_req = false;
    }
    if (xQueueReceive(q, &f, pdMS_TO_TICKS(250)) != pdTRUE) continue;
    deauth_watch(&f);
    bee_observation_t o;
    if (!parse_beacon(&f, &o)) continue;
    sniffer_watch(&f, &o);
    if (table_upsert(&o)) {
      evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
      bus_publish(TOPIC_OBSERVATION, &e);
      s_pub_count++;
    }
  }
}
```

- [ ] **Step 3: Build**

Run: `Set-Location 'C:\bee\firmware-idf'; pio run` — expect success.

- [ ] **Step 4: Commit**

```bash
git add firmware/src/mod/wifi_enum/wifi_enum.h firmware/src/mod/wifi_enum/wifi_enum.cpp
git commit -m "feat(fw): wifi_enum_request_clear() + timed drain loop"
```

### Task 9: Handle the clear ops in `ble_bridge` (caches + module flush)

**Files:**
- Modify: `firmware-idf/src/mod_idf/ble_bridge_idf.cpp` (includes; `A_COMMAND` case ~line 479)

**Interfaces:**
- Consumes: `wifi_enum_request_clear()` (`mod/wifi_enum/wifi_enum.h`), `ble_scan_request_clear()` (`mod_idf/ble_scan.h`).

- [ ] **Step 1: Include the module headers**

Add to the includes:
```c
#include "mod/wifi_enum/wifi_enum.h"
#include "mod_idf/ble_scan.h"
```

- [ ] **Step 2: Add a cache-wipe helper**

Near the cache code:
```c
static void cache_wipe(cache_ent_t* tab, uint32_t cap) { if (tab) memset(tab, 0, sizeof(cache_ent_t) * cap); }
```

- [ ] **Step 3: Intercept the clear ops in `A_COMMAND`**

In the `case A_COMMAND:` block, after decoding `op` and before publishing to the bus, short-circuit the two clear ops:
```c
      if (op == CMD_CLEAR_APS) { cache_wipe(s_cache_ap, CACHE_AP_CAP); wifi_enum_request_clear(); return 0; }
      if (op == CMD_CLEAR_BLE) { cache_wipe(s_cache_ble, CACHE_BLE_CAP); ble_scan_request_clear(); return 0; }
```
(They are bridge-local control ops — no need to reach the bus.)

- [ ] **Step 4: Build**

Run: `Set-Location 'C:\bee\firmware-idf'; pio run` — expect success.

- [ ] **Step 5: Commit**

```bash
git add firmware-idf/src/mod_idf/ble_bridge_idf.cpp
git commit -m "feat(fw): handle CMD_CLEAR_APS/BLE — wipe caches + flush module tables"
```

---

## Phase 3 — App (flutter-engineer)

### Task 10: Track wall-clock last-seen + pin store in `BleService`

**Files:**
- Modify: `mobile-app/lib/services/ble_service.dart:157-191` (maps), `:439-444` (disconnect clear), `:557-585` (ingest)
- Test: `mobile-app/test/ble_service_test.dart` (add cases)

**Interfaces:**
- Produces: `List<Observation> observations` (existing); `DateTime? seenAt(String key)`; `List<PinnedObs> pinnedFor(ObsKind)`; `Future<void> pin(Observation)`, `Future<void> unpin(String key)`, `bool isPinned(String key)`; `Future<void> clearWifiHistory()`, `Future<void> clearBleHistory()`.

- [ ] **Step 1: Write failing tests**

Add to `mobile-app/test/ble_service_test.dart`:
```dart
test('ingest records last-seen from ageSeconds', () {
  final svc = BleService();
  final o = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([1,2,3,4,5,6]),
      rssi: -40, ssid: 'x', ageSeconds: 30, active: false);
  svc.ingest(o);
  final seen = svc.seenAt('wifiAp:01:02:03:04:05:06')!;
  expect(DateTime.now().difference(seen).inSeconds, greaterThanOrEqualTo(29));
});

test('clearWifiHistory drops non-pinned wifi, keeps pinned + ble', () async {
  final svc = BleService();
  final ap = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([1,2,3,4,5,6]), ssid:'a');
  final ap2 = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([7,7,7,7,7,7]), ssid:'b');
  final ble = Observation(kind: ObsKind.bleDev, mac: Uint8List.fromList([9,9,9,9,9,9]));
  svc.ingest(ap); svc.ingest(ap2); svc.ingest(ble);
  await svc.pin(ap);
  await svc.clearWifiHistory();
  expect(svc.observations.where((o)=>o.kind==ObsKind.wifiAp).length, 0); // live map cleared of non-pinned
  expect(svc.isPinned('wifiAp:01:02:03:04:05:06'), true);
  expect(svc.observations.any((o)=>o.kind==ObsKind.bleDev), true);
});
```
(Use the test's existing `SharedPreferences.setMockInitialValues({})` setup, or add it in `setUp`.)

- [ ] **Step 2: Run, verify failure**

Run: `cd mobile-app && flutter test test/ble_service_test.dart` — FAIL (methods undefined).

- [ ] **Step 3: Add the `_seenAt` map + getter**

After `_obs` (line 157):
```dart
  final Map<String, DateTime> _seenAt = {}; // "kind:mac" -> wall-clock last seen
  DateTime? seenAt(String key) => _seenAt[key];
```
In `ingest`, in the local (`else`) branch that sets `_obs[...]`, also set:
```dart
      final key = '${o.kind.name}:${o.macString}';
      _obs[key] = o;
      _seenAt[key] = now().subtract(Duration(seconds: o.ageSeconds));
```
Clear it on disconnect: add `_seenAt.clear();` beside `_obs.clear();` (line 439).

- [ ] **Step 4: Add the pin store**

Add a small model near the top of the file (or in `models/observation.dart`):
```dart
class PinnedObs {
  final String key; final int kindIndex; final String label; final int rssi;
  final int pinnedAtMs; final int lastSeenAtMs;
  PinnedObs(this.key, this.kindIndex, this.label, this.rssi, this.pinnedAtMs, this.lastSeenAtMs);
  Map<String,dynamic> toJson() => {'k':key,'ki':kindIndex,'l':label,'r':rssi,'p':pinnedAtMs,'s':lastSeenAtMs};
  static PinnedObs fromJson(Map<String,dynamic> j) =>
    PinnedObs(j['k'], j['ki'], j['l'], j['r'], j['p'], j['s']);
}
```
In `BleService`, add an in-memory map loaded from prefs at construction:
```dart
  static const _pinsPrefsKey = 'recon_pins_v1';
  final Map<String, PinnedObs> _pins = {};
  Future<void> _loadPins() async {
    final p = await SharedPreferences.getInstance();
    final raw = p.getString(_pinsPrefsKey);
    if (raw == null) return;
    for (final e in (jsonDecode(raw) as List)) {
      final po = PinnedObs.fromJson(e as Map<String,dynamic>);
      _pins[po.key] = po;
    }
    notifyListeners();
  }
  Future<void> _savePins() async {
    final p = await SharedPreferences.getInstance();
    await p.setString(_pinsPrefsKey, jsonEncode(_pins.values.map((e)=>e.toJson()).toList()));
  }
  bool isPinned(String key) => _pins.containsKey(key);
  List<PinnedObs> pinnedFor(ObsKind k) =>
      _pins.values.where((p)=>p.kindIndex==k.index).toList();
  Future<void> pin(Observation o) async {
    final key = '${o.kind.name}:${o.macString}';
    final label = o.ssid?.isNotEmpty == true ? o.ssid! : (o.name ?? o.macString);
    final seen = _seenAt[key] ?? now();
    _pins[key] = PinnedObs(key, o.kind.index, label, o.rssi, now().millisecondsSinceEpoch,
        seen.millisecondsSinceEpoch);
    await _savePins(); notifyListeners();
  }
  Future<void> unpin(String key) async { _pins.remove(key); await _savePins(); notifyListeners(); }
```
Call `_loadPins()` from the constructor (fire-and-forget). Add `import 'dart:convert';` and ensure `shared_preferences` is imported.

- [ ] **Step 5: Add the clear methods**

```dart
  Future<void> clearWifiHistory() async {
    if (isConnected) await _writeCommand(buildCommand(BeeCommand.clearAps));
    _obs.removeWhere((k, o) => o.kind != ObsKind.bleDev && o.kind != ObsKind.port && !isPinned(k));
    _seenAt.removeWhere((k, _) => k.startsWith('wifiAp:') || k.startsWith('wifiSta:'));
    notifyListeners();
  }
  Future<void> clearBleHistory() async {
    if (isConnected) await _writeCommand(buildCommand(BeeCommand.clearBle));
    _obs.removeWhere((k, o) => o.kind == ObsKind.bleDev && !isPinned(k));
    _seenAt.removeWhere((k, _) => k.startsWith('bleDev:'));
    notifyListeners();
  }
```
(Use the existing command-write path — match the method name/guard `_writeCommand`/`isConnected` already used for netscan commands in this file; adjust names to the actual API.)

- [ ] **Step 6: Run tests, verify pass**

Run: `cd mobile-app && flutter test test/ble_service_test.dart` — PASS.

- [ ] **Step 7: Commit**

```bash
git add mobile-app/lib/services/ble_service.dart mobile-app/lib/models/observation.dart mobile-app/test/ble_service_test.dart
git commit -m "feat(app): last-seen tracking, pin store, and clear-history commands"
```

### Task 11: Rebuild the RECON WiFi + BLE tabs into Pinned/Active/Seen

**Files:**
- Modify: `mobile-app/lib/main.dart:1653-1747` (`_NetworkScreen`, `_ObsList`), `:2127-2174` (`_ObsTile`)
- Test: `mobile-app/test/widget_test.dart` (add a section-routing widget test)

**Interfaces:**
- Consumes: `bee.observations`, `bee.seenAt`, `bee.pinnedFor`, `bee.isPinned`, `bee.pin`, `bee.unpin`, `bee.clearWifiHistory`, `bee.clearBleHistory`.

- [ ] **Step 1: Write a failing widget test**

Add to `mobile-app/test/widget_test.dart` a test that pumps a `_SectionedObsList` (new widget) with a mix of active/inactive/pinned observations and asserts the section headers render in order and no mac appears twice. (Follow the file's existing pump/setup pattern.)

- [ ] **Step 2: Run, verify failure**

Run: `cd mobile-app && flutter test test/widget_test.dart` — FAIL (widget undefined).

- [ ] **Step 3: Add a `_SectionedObsList` widget**

Replace the two `_ObsList(wifi, ...)` / `_ObsList(ble, ...)` usages with `_SectionedObsList(kind: ObsKind.wifiAp-group | ObsKind.bleDev, ...)`. The widget:
- Pulls this tab's live observations from `bee.observations` (WiFi tab = non-ble/non-port/non-anomaly; BLE tab = bleDev), plus `bee.pinnedFor(kind)`.
- Buckets: pinned keys first (from pins), then `active==true` & unpinned, then `active==false` & unpinned.
- Renders three `_sectionHeader` rows ("📌 PINNED", "● ACTIVE", "○ SEEN") each followed by its tiles; hides an empty section.
- Passes a `pinned`/`active`/`lastSeen` context into `_ObsTile`.

Keep the `_NetworkScreen` tab counts as `active.length` for the tab label (or total — pick total to match today; document the choice inline).

- [ ] **Step 4: Extend `_ObsTile` for pin + last-seen**

Add optional params `bool pinned`, `bool active`, `DateTime? lastSeen`. Render:
- Leading dot ● (active, amber) / ○ (seen, dim) before the kind emoji.
- Subtitle appends `· last seen ${_ago(lastSeen)}` when `!active` and `lastSeen != null` (`_ago` → "3m ago" / "just now" helper).
- Trailing: a 📌 toggle (`IconButton`) calling `bee.pin(o)` / `bee.unpin(key)`; keep the existing netscan `travel_explore` action for WiFi APs.
- BLE title prefers `o.name` when non-null.

- [ ] **Step 5: Add the Clear action**

In `_NetworkScreen`, add a Clear affordance per tab (e.g. a trailing `IconButton(Icons.delete_sweep)` in the tab strip or a small button under the TabBar) that opens a confirm dialog and calls `bee.clearWifiHistory()` / `bee.clearBleHistory()`. Dialog copy: "Clear seen WiFi networks? Pinned networks are kept." / BLE equivalent.

- [ ] **Step 6: Run tests + analyze**

Run: `cd mobile-app && flutter test` and `flutter analyze`. Expected: tests PASS, no new analyzer errors.

- [ ] **Step 7: Commit**

```bash
git add mobile-app/lib/main.dart mobile-app/test/widget_test.dart
git commit -m "feat(app): RECON Pinned/Active/Seen sections + last-seen + Clear (WiFi+BLE)"
```

### Task 12: Full suite + deferred device smoke

**Files:** none (verification)

- [ ] **Step 1: Run the full app suite**

Run: `cd mobile-app && flutter test` — all green.

- [ ] **Step 2: Run host firmware tests**

Run the `firmware/test/host` suite — `test_tlv_recon` + `test_persist` green.

- [ ] **Step 3: Deferred manual on-device smoke**

Flash, connect, confirm: full history dumps on connect; a WiFi + a BLE network can be pinned; Clear collapses the list and keeps pins; a still-present network returns to Active within ~90 s. Verify via adb screenshots only (opening the pio serial monitor on COM14 resets the BEE and drops the app link — see memory). Record the result; do not claim pass without running it.

- [ ] **Step 4: Finish the branch**

Announce and use superpowers:finishing-a-development-branch.

---

## Self-Review notes

- **Spec coverage:** age/active (Tasks 2,4), BLE name (Tasks 1,2,4,7), split cache (Task 6), clear ops + safe flush (Tasks 3,7,8,9,10), pins (Task 10), sections/last-seen/Clear UI (Task 11), docs (Task 5), tests (Tasks 2,4,10,11,12). All spec sections map to a task.
- **Type consistency:** `tlv_encode_obs(o, buf, cap, now_ms)` used identically in Task 2 header + all callers. `ageSeconds`/`active`/`name` named identically across `observation.dart`, `tlv.dart`, tests. `wifi_enum_request_clear()`/`ble_scan_request_clear()` names match between definition (Tasks 7,8) and caller (Task 9). `BeeCommand.clearAps/clearBle` match op values 0x0050/0x0051 across firmware + Dart.
- **Assumption to verify during execution:** `BleService`'s exact connected-guard + command-write method names (`isConnected`/`_writeCommand`) — Task 10 Step 5 says to match the actual API used by the netscan commands in the same file. The netscan target/command writes already exist there; reuse that path.
