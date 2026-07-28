# RECON revamp — Active / Seen / Pin / Clear (WiFi + BLE)

**Date:** 2026-07-28
**Status:** Design (approved in principle; pending written-spec review)
**Threads:** DEFCON-prep UI polish (thread 2). Follows the CYT rollback
(`2026-07-27-cyt-rollback-defcon-design.md`).

## Problem

The RECON screen is a single flat list of every network the BEE has ever seen.
After a few days uptime that list is 270+ entries and unusable. There is no way
to tell what is *in range right now* vs. historical, no last-seen timestamp, no
way to clear the backlog, and no way to protect specific networks from being
lost when the list is cleared.

Applies to **both** the WiFi tab and the BLE tab of the RECON screen.

## Goals

- **Active** section: what the BEE currently sees (firmware's own presence notion).
- **Seen** section: everything else the BEE has on record, each with a
  "last seen X ago" readout.
- **Pin**: user marks a network so it is never lost — survives Clear, survives
  reconnect, survives the firmware dropping it.
- **Clear**: wipe the historical backlog on demand, on both the phone and the
  firmware, keeping pinned entries.
- Full history is delivered on (re)connect, so the phone shows the BEE's whole
  ledger, not just what it re-broadcast while connected.

## Non-goals

- No change to the Hosts tab (netscan results).
- No server/cloud persistence — pins are local to the phone.
- No RSSI history / signal graphing (post-launch).
- SHADOW stays gated off (`kShadowEnabled`); untouched here.

## Source of truth: reuse the bridge's existing replay cache

`ble_bridge_idf` **already** snapshots-on-connect. Its replay cache (`s_cache`,
`CACHE_CAP 512`) stores the full `bee_observation_t` for each distinct
`(origin, kind, mac)` — **including the original `ts_ms`** — and on GATT
subscribe replays the whole cache to ScanStream, **bypassing the event bus**
(no gossip/vpet re-drive). This is the "full dump on connect" the feature needs;
we extend it rather than build new per-module snapshot iterators.

**Change: split the one shared cache into per-kind caches** so WiFi and BLE
history can't evict each other, and so each matches its ledger's depth:

| Cache | Cap | Holds | On full |
|-------|-----|-------|---------|
| `s_cache_ap`   | **2048** | `OBS_WIFI_AP` (+ `OBS_WIFI_STA`) | drop-new |
| `s_cache_ble`  | **512**  | `OBS_BLE_DEV` | drop-new |
| `s_cache_misc` | **512**  | everything else (anomaly/port/csi/…) | (as today) |

`cache_put` routes by `o->kind`; the resync replay walks all three. Total PSRAM
≈ (2048+512+512) × sizeof(cache_ent_t) ≈ 0.16 MB — fine on the 8 MB PSRAM.

**Consequence for the two module dedup tables** (`wifi_enum` `ap_ent_t` cap 2048,
`ble_scan` `dev_ent_t` cap 512): they stay as-is. They are the *live* dedup /
refresh gate that decides *when* to publish; the phone-facing ledger is the
bridge cache. `dev_ent_t` does **not** need to grow or stop reclaiming — its
30 s reclaim only affects how soon a re-seen BLE device re-publishes (which
refreshes the cache's `ts_ms` → the device reads Active again). The BLE
"retain full data, 512-cap, drop-new" outcome chosen by the owner is delivered
by `s_cache_ble`, not by `dev_ent_t`.

## Age & Active — derived from `ts_ms` at encode time

`bee_observation_t.ts_ms` (firmware uptime millis of the sighting) is already
stored in the cache but is not currently serialized. We serialize a derived age:

- **Live obs**: `ts_ms = now` → age ≈ 0, active = true (unchanged behaviour,
  the value now just reaches the wire).
- **Replayed obs** (cache): carries the original `ts_ms`.
- **Encoder** derives, using a `now_ms` passed in by the caller:
  - `age_s = min((now_ms - ts_ms) / 1000, 65535)` — saturating u16.
  - `active = age_s < ACTIVE_TTL_S`.
- `ACTIVE_TTL_S` is one firmware constant, default **90 s** (tunable),
  independent of the 30 s table-refresh cadence.

`tlv_encode_obs` gains a `now_ms` parameter (see Wire). **Sentinel: `now_ms == 0`
means "no age info" → encode `age_s = 0, active = 1`.** Gossip passes `0` (a
relayed peer record's age is meaningless across nodes' unsynced clocks); the
phone-link path (`ble_bridge`) passes the real `now_ms()`. Only the phone
consumes age, and it only ever receives records via `ble_bridge`, so gossip's
sentinel values are never displayed.

## Wire changes (protocol-guardian owns; both sides move together)

All additions are **trailing** fields so a decoder that stops at the old length
still parses (forward-compatible), exactly like the `TLV_ANOM` extension.

### `bee_observation_t.ble` (evt.h)

Add an advertised-name field to the BLE union arm. The union's largest arm is
`wifi_ap.ssid[33]`, and the struct is `static_assert(sizeof <= 52)`, so the BLE
arm must stay ≤ 33 bytes:

```c
struct { uint16_t appearance; char name[30]; } ble;  // 32 B ≤ 33; name NUL-term, ≤29 chars
```

`ble_scan` populates `name` from the parsed advertisement (`f->name`,
`strnlen ≤ 29`) on every sighting; empty when the advert carries no name.

### `tlv_encode_obs` signature

```c
uint16_t tlv_encode_obs(const bee_observation_t* o, uint8_t* buf, uint16_t cap,
                        uint32_t now_ms);   // now_ms==0 → age_s=0, active=1
```

Callers updated: `ble_bridge_idf.cpp` (`add_obs`, passes `now_ms()`),
`gossip.cpp:130` (passes `0`), `firmware/test/host/test_persist.cpp:99`
(passes `0`). The encode scratch buffer `uint8_t v[48]` still fits both extended
records (AP max 45 B, BLE max 42 B).

### `TLV_AP` (0x01)

Current: `mac(6) rssi(1) ch(1) flags(1) ssid_len(1) ssid(sl)` — min 10. Append:

```
age_s   : u16 LE
active   : u8
```

Decoder reads ssid as today; **if ≥ 3 bytes remain** reads age_s+active, else
defaults `age_s=0, active=1`.

### `TLV_BLE` (0x03)

Current: `mac(6) rssi(1) appearance(2)` — min 9. Append:

```
name_len : u8         0..29
name     : name_len bytes (UTF-8 advertised name; may be empty)
age_s    : u16 LE
active   : u8
```

Decoder reads appearance as today; if bytes remain reads
name_len+name+age_s+active; defaults as above when absent. (Firmware's
`tlv_decode_obs` ignores the trailing bytes — mesh doesn't need name/age.)

### New command ops (Command char `BEE00101`)

| Op | Value | Effect |
|----|-------|--------|
| `CMD_CLEAR_APS` | `0x0050` | Wipe WiFi history (bridge AP cache + `wifi_enum` table) |
| `CMD_CLEAR_BLE` | `0x0051` | Wipe BLE history (bridge BLE cache + `ble_scan` table) |

Added to `command_op_t` (evt.h) and the Dart `BeeCommand` enum. Values are from
the unused space (0x0020/0x0040/0x0041 retired). No config keys added.

## Clear — cross-task-safe table flush

`ble_bridge` handles the two ops in its command path (it is the command entry
point and owns the caches). It:

1. Zeroes the relevant bridge cache(s) — safe, same task (`ble_task`).
2. Requests the owning module flush its dedup table via a **request flag**, so
   the memset happens on the table's own task (no data race):
   - `wifi_enum_request_clear()` sets an internal `volatile bool`; `enum_task`
     checks it each loop iteration and, when set, `memset`s `s_tab`, resets
     `s_ap_count`, clears the flag. `enum_task`'s `xQueueReceive` timeout drops
     from `portMAX_DELAY` to `pdMS_TO_TICKS(250)` so the flag is honoured within
     ≤250 ms even with no frames arriving.
   - `ble_scan_request_clear()` sets an internal `volatile bool`; checked at the
     top of `handle_report` (advert-driven; clears on the next advert, typically
     within tens of ms at a con). `s_seen/s_pub` left as lifetime counters.

Both new functions are declared in a small public header per module
(`wifi_enum.h`, `ble_scan.h`) so `ble_bridge` can call them across the module
boundary without touching internals.

Pinned entries live on the phone (see below) and are untouched by Clear.

## App changes (`mobile-app/`)

### Data model (`models/observation.dart`, `protocol/tlv.dart`)

`Observation` gains two decoded fields (still immutable, defaulted for
back-compat): `int ageSeconds = 0`, `bool active = true`, plus `String? name`
(BLE). The decoder fills them from the new trailing wire fields.

### `BleService` (`services/ble_service.dart`)

- On `ingest`, record wall-clock last-seen in a parallel map keyed like `_obs`:
  `_seenAt['${o.kind.name}:${o.macString}'] = now().subtract(Duration(seconds: o.ageSeconds))`.
  "X ago" = `now - _seenAt[key]`, so it counts up smoothly while connected.
  Cleared with `_obs` on disconnect.
- **Pins** — phone-local via `shared_preferences` (already a dependency). A pin
  stores a snapshot so it renders even if never re-sent:
  `{kind, mac, label, lastRssi, pinnedAtMs, lastSeenAtMs}`, keyed `"kind:mac"`,
  JSON-encoded under one prefs key. API: `pin(Observation)`, `unpin(key)`,
  `isPinned(key)`, `pinnedFor(ObsKind)`. Survives Clear and reconnect; a live
  record for a pinned mac refreshes its live fields, keeps the pin.
- `clearWifiHistory()` / `clearBleHistory()`: send `CMD_CLEAR_APS` /
  `CMD_CLEAR_BLE` via `buildCommand`, and drop all **non-pinned** entries of that
  kind from `_obs` + `_seenAt`.

### RECON tab layout (WiFi and BLE, identical structure)

Both `_ObsList` usages become a sectioned list with three collapsible sections
in order (an entry appears in exactly one — pinned wins over active/seen):

1. **📌 Pinned** — all pins for this tab, always shown; each row shows a
   ● (active) / ○ (seen) dot + "X ago".
2. **● Active** — `active == true`, not pinned; sorted by RSSI.
3. **○ Seen** — `active == false`, not pinned; sorted by most-recently-seen;
   each row shows "last seen X ago".

A **Clear** action per tab (app-bar / section trailing) opens a confirm dialog
("Clear N seen WiFi networks? Pinned networks are kept.") → calls
`clearWifiHistory()` / `clearBleHistory()`. Pin/unpin is a per-row affordance
(long-press or trailing icon). BLE rows prefer the advertised `name`, falling
back to mac + appearance label. WiFi AP rows keep the existing netscan tap.

## Error handling / edge cases

- **Pre-change firmware** (no age/active/name on wire): decodes as
  `age_s=0, active=true, name=null` → all rows land in Active, "just now".
  Degrades to today's behaviour, no crash.
- **Cache full (2048 AP / 512 BLE)**: drop-new; existing entries + pins
  unaffected.
- **Clear while disconnected**: command send no-ops on the wire; the phone still
  clears its non-pinned view. On reconnect the firmware re-dumps what it holds.
- **Pinned mac never re-seen**: stays in Pinned, ○, "X ago" frozen at its
  snapshot's `lastSeenAtMs`.
- **Snapshot spans many chunks**: handled by existing ScanStream chunk
  reassembly + CRC; no new framing.

## Testing

**Firmware (host serializer test, `firmware/test/host/`):**
- `TLV_AP` round-trips with age_s/active appended; a decoder reading the old
  length ignores the tail.
- `TLV_BLE` round-trips name + age_s + active; empty name (`name_len=0`) works;
  name truncates at 29.
- `age_s` saturates at 65535; `active` flips at the TTL boundary; `now_ms==0`
  yields `age_s=0, active=1`.

**App (`flutter test`, no device):**
- Decoder parses the new trailing fields; back-compat short record →
  `age_s=0, active=true, name=null`.
- Section routing: pinned-before-active-before-seen, no duplication.
- Pin persists across a simulated reconnect (pin renders with zero live records).
- Clear drops non-pinned, keeps pinned, emits the correct command op.

**On-device smoke (deferred, manual, adb screenshots):** connect → full history
dumps; pin a network; Clear → pinned survives, list collapses; re-seen network
returns to Active.

## Work breakdown (ownership)

1. **protocol-guardian** — `tlv_encode_obs` `now_ms` param + AP/BLE trailing
   age/active + BLE name; `bee_observation_t.ble.name`; `CMD_CLEAR_APS/BLE`;
   Dart `tlv.dart` / `observation.dart` / `wire.dart` mirror; update
   `docs/ARCHITECTURE.md`, `docs/PROTOCOL.md`, `firmware/README.md` C2 tables;
   host round-trip tests. Wire contract fixed first.
2. **firmware-engineer** — split bridge cache into `s_cache_ap/ble/misc` +
   route + resync-all; `ACTIVE_TTL_S`; `wifi_enum` name/no-op + `wifi_enum.h`
   `wifi_enum_request_clear()` + timed drain loop; `ble_scan` name capture +
   `ble_scan.h` `ble_scan_request_clear()`; `ble_bridge` `CMD_CLEAR_*` handling.
3. **flutter-engineer** — `Observation` fields; `BleService` `_seenAt` + pin
   store (`shared_preferences`) + clear methods; rebuild both RECON tabs into
   Pinned/Active/Seen with Clear + pin affordances.

Sequenced protocol → firmware → app so the wire contract is fixed before either
side implements against it.
