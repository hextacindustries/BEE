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
  reconnect, survives the firmware dropping it from its table.
- **Clear**: wipe the historical backlog on demand, on both the phone and the
  firmware table, keeping pinned entries.
- Full history is delivered on (re)connect, so the phone shows the BEE's whole
  ledger, not just what it happened to re-broadcast while connected.

## Non-goals

- No change to the Hosts tab (netscan results).
- No server/cloud persistence — pins are local to the phone.
- No RSSI history / signal graphing (post-launch).
- SHADOW stays gated off (`kShadowEnabled`); untouched here.

## Source-of-truth model

The firmware tables become the authoritative ledger; the phone is a view over
them plus a phone-local pin set.

| | WiFi (`wifi_enum`, shared tree) | BLE (`ble_scan_idf`, IDF tree) |
|---|---|---|
| Table | `ap_ent_t` cap **2048**, never evicts (drop-new-on-full) | `dev_ent_t` cap **512** |
| Today stores | mac, rssi, channel, flags, ssid, `last_ms` | mac, `last_ms` only |
| Change | none to storage; add snapshot + clear + age/active | **grow `dev_ent_t`** to also retain rssi, name[32], appearance; **stop reclaiming** (drop-new-on-full, matching WiFi); keep cap 512 |

**BLE decision (owner):** retain full per-device data (rssi + name +
appearance), keep the 512 cap, no-evict. BLE history therefore caps at 512
devices — accepted tradeoff. `dev_ent_t` grows to:

```c
typedef struct {
  bool     used;
  uint8_t  mac[6];
  int8_t   rssi;
  uint16_t appearance;
  uint8_t  name_len;        // 0..32
  char     name[32];        // BLE advertised name if present, else empty
  uint32_t last_ms;
} dev_ent_t;                 // 512 * ~46 B ≈ 23 KB PSRAM
```

`table_upsert` must be given rssi/name/appearance so it can refresh them on
re-sighting, and the reclaim-on-age branch (line 48) is removed so aged BLE
devices stay in the ledger until the table is full.

## Age & Active — one mechanism, no new struct field

`bee_observation_t` already carries `ts_ms` (firmware uptime millis). It is not
currently serialized. We reuse it:

- **Live path** (module publishes a fresh sighting): `ts_ms = now` → age ≈ 0,
  active = true. Unchanged from today except the value now reaches the wire.
- **Snapshot path** (table dump on connect): the emitter sets
  `ts_ms = entry.last_ms`.
- **Encoder** (`proto/tlv.cpp`) derives, at serialize time:
  - `age_s = clamp((now_ms - ts_ms) / 1000, 0, 65535)` — saturating u16.
  - `active = age_s < ACTIVE_TTL_S`.

`ACTIVE_TTL_S` is a single firmware constant, default **90 s** (tunable). It is
independent of the 30 s table-refresh cadence: a device re-seen within 90 s
reads Active; after that it drops to Seen until seen again.

The encoder needs `now_ms` — it is threaded in as a serialize parameter (the
BLE-bridge/gossip callers already run with a clock available). Gossip/peer
records that lack a meaningful local `ts_ms` encode `age_s = 0, active = 1`
(a relayed peer sighting is "current as of relay"); this preserves existing
gossip behaviour.

## Wire changes (protocol-guardian owns; both sides move together)

All additions are **trailing** fields so old decoders that stop at the current
length keep working.

### `TLV_AP` (WiFi AP)

Current: `mac(6) rssi(1) ch(1) flags(1) ssid_len(1) ssid(sl)` — min 10.
Append after ssid:

```
age_s   : u16 LE   seconds since last seen (saturating)
active  : u8       1 = seen within ACTIVE_TTL_S, else 0
```

Decoder reads ssid as today, then **if ≥ 3 bytes remain** reads age_s+active;
if absent, defaults `age_s = 0, active = 1` (back-compat with pre-change fw).

### `TLV_BLE` (BLE device)

Current: `mac(6) rssi(1) appearance(2)` — min 9. Append:

```
name_len : u8        0..32
name     : name_len bytes (UTF-8, advertised name; may be empty)
age_s    : u16 LE
active   : u8
```

Decoder reads appearance as today, then if bytes remain reads
name_len+name+age_s+active; defaults as above when absent.

### New command ops (Command char `BEE00101`)

| Op | Value | Effect |
|----|-------|--------|
| `CMD_CLEAR_APS` | `0x0050` | Wipe the WiFi AP table (`wifi_enum_clear()`) |
| `CMD_CLEAR_BLE` | `0x0051` | Wipe the BLE device table (`ble_scan_clear()`) |

Values chosen from the unused space (0x0020/0x0040/0x0041 are retired; 0x0050+
is fresh). No config keys added.

### Full-table snapshot on connect

No new command. On GATT client subscribe/connect, `ble_bridge` streams a full
snapshot of both tables to ScanStream **directly, bypassing the event bus**, so
the dump does not re-drive gossip (`espnow_io`) or the vpet. Each table module
exposes a snapshot iterator:

```c
// count entries copied into out (up to max); each carries ts_ms = last_ms
int wifi_enum_snapshot(bee_observation_t* out, int max);
int ble_scan_snapshot (bee_observation_t* out, int max);
void wifi_enum_clear(void);
void ble_scan_clear(void);
```

`ble_bridge` chunks the snapshot through the existing TLV/ScanStream framing
(same encoder, same CRC) — a snapshot record is byte-identical to a live one,
it just carries a non-zero `age_s`.

## App changes (`mobile-app/`)

### Data model

`Observation` gains two decoded fields (still immutable):

- `int ageSeconds` (from wire; 0 when absent)
- `bool active` (from wire; true when absent)

`BleService` records a wall-clock last-seen when it ingests a record:
`lastSeenAt = DateTime.now().subtract(Duration(seconds: ageSeconds))`, stored
alongside the observation in the `_obs` map (keyed `"kind:mac"` as today, newest
wins). "X ago" in the UI is `now - lastSeenAt`, so it keeps counting up while
connected without needing fresh firmware frames.

### Pins — phone-local, `shared_preferences`

A pin stores a **snapshot** of the record so it renders even if the firmware
never sends it again: `{kind, mac, label (ssid/name), lastRssi, pinnedAt,
lastSeenAt}`. Keyed `"kind:mac"`. Pins survive Clear and reconnect. When a live
/ snapshot record arrives for a pinned mac, its live fields (rssi, lastSeenAt,
active) update in place; the pin flag stays.

### RECON tab layout (WiFi and BLE, identical structure)

Three sections, each collapsible, in order:

1. **📌 Pinned** — all pinned entries for this tab. Always shown even if not
   currently reported. Each row shows an ● (active) / ○ (seen) dot + "X ago".
2. **● Active** — `active == true`, **not pinned**. Sorted by RSSI (strongest
   first).
3. **○ Seen** — `active == false`, **not pinned**. Sorted by most-recently-seen.
   Each row shows "last seen X ago".

An item appears in exactly one section (pinned takes precedence over
active/seen) — no duplication. A **Clear** action (trailing app-bar / section
action) on each tab:

- Confirm dialog ("Clear N seen WiFi networks? Pinned networks are kept.").
- On confirm: send `CMD_CLEAR_APS` (or `CMD_CLEAR_BLE`), and drop all
  non-pinned entries of that kind from the phone's `_obs` map. Pinned entries
  remain; their live dot goes ○ until seen again.

Pin/unpin is a per-row affordance (long-press or trailing icon).

BLE rows show the advertised **name** when present (new wire field), falling
back to the mac + an appearance label as today.

## Error handling / edge cases

- **Pre-change firmware** (no age/active on wire): everything decodes as
  `age_s=0, active=true` → all rows land in Active, "just now". Degrades to
  today's behaviour, no crash.
- **BLE table full (512)**: new devices are dropped (logged), existing entries
  and pins unaffected. Consistent with WiFi's drop-new-on-full.
- **Clear while disconnected**: the command send no-ops on the wire; the phone
  still clears its non-pinned view. On reconnect the firmware re-dumps whatever
  it still holds. (Firmware clear only happens when connected — acceptable.)
- **Pinned mac never re-seen**: stays in Pinned, ○, with its last-known "X ago"
  frozen at `pinnedAt`'s lastSeenAt.
- **Snapshot larger than one chunk**: handled by existing ScanStream chunk
  reassembly + CRC; no new framing.

## Testing

**Firmware (host-testable serializer):**
- `TLV_AP` round-trips with age_s/active appended; a decoder reading the old
  length ignores the tail.
- `TLV_BLE` round-trips name + age_s + active; empty name (`name_len=0`) works.
- `age_s` saturates at 65535; `active` flips at the TTL boundary.
- `ble_scan` upsert refreshes rss/name/appearance on re-sighting; no reclaim of
  aged entries; drop-new when full.

**App (`flutter test`, no device):**
- Decoder parses the new trailing fields; back-compat path (short record)
  yields `age_s=0, active=true`.
- Section routing: pinned-before-active-before-seen, no duplication.
- Pin persists across a simulated reconnect (pin snapshot renders with zero
  live records present).
- Clear drops non-pinned, keeps pinned, and emits the correct command op.

**On-device smoke (deferred, manual):** connect, confirm full history dumps,
pin a network, Clear, confirm pinned survives and the list collapses.
(adb screenshots per the serial-monitor-reset constraint.)

## Work breakdown (ownership)

1. **protocol-guardian** — extend `TLV_AP`/`TLV_BLE` (encoder threads `now_ms`,
   derives age/active), add `CMD_CLEAR_APS/BLE`, define the snapshot-on-connect
   contract; update the Dart mirror + `docs/ARCHITECTURE.md` / `PROTOCOL.md` and
   `firmware/README.md` C2 tables. Guard with round-trip tests.
2. **firmware-engineer** — `wifi_enum`: `wifi_enum_snapshot()` + `wifi_enum_clear()`;
   `ble_scan_idf`: grow `dev_ent_t`, drop the reclaim branch, capture rssi/name/
   appearance, `ble_scan_snapshot()` + `ble_scan_clear()`; `ble_bridge`: dump on
   connect (direct-to-link) + handle the two clear ops; `ACTIVE_TTL_S` constant.
3. **flutter-engineer** — `Observation` fields + `BleService` lastSeenAt + pin
   store (`shared_preferences`); rebuild both RECON tabs into Pinned/Active/Seen
   with Clear + pin affordances.

Sequenced protocol → firmware → app so the wire contract is fixed before either
side implements against it.
