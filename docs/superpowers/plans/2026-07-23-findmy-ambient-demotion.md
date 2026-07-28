# Find My Ambient Demotion — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Demote Apple Find My / AirTag from a threat alert to a quiet ambient readout — keep detection, drop it from the persistence engine and the threat stream, and show an approximate "Find My nearby: N" count on the alerts dashboard header.

**Architecture:** Firmware keeps emitting `ANOM_BLE_AIRTAG` but the persistence engine stops consuming it. The app stops routing `bleAirtag` into the threat-alert stream, feeds those sightings into a short-TTL presence map instead, reframes the copy to neutral, and renders a passive count on the alerts dashboard.

**Tech Stack:** ESP-IDF C++ (firmware-idf), Flutter/Dart (mobile-app), Dart `flutter_test`.

## Global Constraints

- **Wire vocabulary is unchanged.** `ANOM_BLE_AIRTAG` keeps enum value `5`. No renumbering, no reserved slot.
- **Detection stays.** `ble_scan_idf.cpp` is not modified; BEE still sees and emits Find My beacons.
- **Honesty copy (verbatim intent):** the UI/docs must not claim to identify a specific tag, distinguish the operator's own gear from a stalker's, or state that any device is following the operator. Copy is presence-only, and the count is labeled approximate because Find My addresses rotate.
- **Only Find My changes.** Flipper / skimmer / Flock remain immediate threat alerts and persistence-eligible.
- **Hardware safety:** COM14 is the live BEE. Building firmware is fine; do NOT flash COM14, and do NOT open a serial monitor on it (it resets the device and drops the app's BLE link).
- **Git staging discipline:** stage only the files each task names (`git add <paths>`). Never `git add -A`/`.`/`-u` or `git commit -a` — the working tree carries unrelated uncommitted changes.

---

### Task 1: Firmware — exclude Find My from the persistence engine

**Files:**
- Modify: `firmware/src/mod/persist/persist.cpp:64-68`
- Modify: `firmware/src/core/evt.h:46`

**Interfaces:**
- Consumes: `ANOM_BLE_AIRTAG`, `ANOM_BLE_FLIPPER`, `ANOM_BLE_FLOCK` from `evt.h`.
- Produces: nothing new. Behavioral change only — `anom_is_ble_device(ANOM_BLE_AIRTAG)` now returns `false`.

**Note on testing:** `persist.cpp` is excluded from the host test harness (`firmware/test/host/run.sh` filters it out — it has Arduino deps), so `anom_is_ble_device` cannot be unit-tested there. Verification is a clean firmware build. This is a two-line logic/comment change; the reviewer verifies by reading.

- [ ] **Step 1: Narrow the tracked-anomaly range**

In `firmware/src/mod/persist/persist.cpp`, replace the block at lines 64-68:

```cpp
// BLE-device anomalies (AirTag/Flipper/skimmer/Flock) are positively identified by payload, so
// their rotating address is irrelevant — treat them as high-attention TRACKER-tier devices.
static bool anom_is_ble_device(uint8_t subtype) {
  return subtype >= ANOM_BLE_AIRTAG && subtype <= ANOM_BLE_FLOCK;
}
```

with:

```cpp
// BLE-device anomalies worth persistence-tracking: Flipper/skimmer/Flock have stable or fixed
// addresses, so tracking them across time+location is honest. Apple Find My (AirTag) is EXCLUDED —
// its address rotates every ~15 min, so it can't be correlated across sightings, and passive BLE
// can't tell the operator's own gear from a stalker's. Find My stays detection-only (see
// evt.h ANOM_BLE_AIRTAG): ble_scan still emits it and the app shows an ambient count, but it never
// enters the persistence table and never becomes an OBS_SHADOW.
static bool anom_is_ble_device(uint8_t subtype) {
  return subtype >= ANOM_BLE_FLIPPER && subtype <= ANOM_BLE_FLOCK;
}
```

- [ ] **Step 2: Update the enum comment**

In `firmware/src/core/evt.h`, replace line 46:

```cpp
  ANOM_BLE_AIRTAG  = 5,  // Apple Find My tracker (AirTag-class): mfg 0x004C, offline-find type 0x12
```

with:

```cpp
  ANOM_BLE_AIRTAG  = 5,  // Apple Find My device: mfg 0x004C, offline-find type 0x12. DETECTION-ONLY /
                         // ambient — excluded from the persistence engine (rotating address can't be
                         // correlated; passive BLE can't tell own gear from a stalker's). App shows a
                         // quiet nearby-count; never a threat alert, never an OBS_SHADOW.
```

- [ ] **Step 3: Build the firmware to verify it compiles**

Run (does NOT flash — build only):
```bash
cd firmware-idf && pio run
```
Expected: `SUCCESS` (build completes). If the toolchain is not set up in this environment, note that and rely on reviewer read-through — do not flash COM14 to "test."

- [ ] **Step 4: Commit**

```bash
git add firmware/src/mod/persist/persist.cpp firmware/src/core/evt.h
git commit -m "feat(persist): exclude Find My/AirTag from persistence tracking

Find My addresses rotate and can't be correlated across sightings, and
passive BLE can't distinguish the operator's own gear from a stalker's —
so it never belonged in the persistence table. Detection is unchanged
(ble_scan still emits ANOM_BLE_AIRTAG); it just stops becoming a shadow.

Co-Authored-By: Claude Opus 4.8 <noreply@anthropic.com>"
```

---

### Task 2: App model — reframe Find My copy from threat to ambient

**Files:**
- Modify: `mobile-app/lib/models/observation.dart:163-164` (`anomHeadline`), `:189-190` (`anomBadge`)
- Test: `mobile-app/test/protocol_test.dart:193-198`

**Interfaces:**
- Consumes: `AnomSubtype.bleAirtag`.
- Produces: `Observation.anomHeadline` returns `'FIND MY DEVICE'` for `bleAirtag`; `Observation.anomBadge` returns `'nearby'` for `bleAirtag`. (`anomIsHot` already returns `false` for `bleAirtag`; `anomIsBle` already returns `true` — both unchanged. Leave `bleAirtag` in `anomIsBle`: it is semantically a BLE anomaly and no consumer requires its removal.)

- [ ] **Step 1: Update the failing test expectations**

In `mobile-app/test/protocol_test.dart`, change the airtag block (lines 193-198) to:

```dart
      final airtag = bleAnom(5);
      expect(airtag.anomKind, AnomSubtype.bleAirtag);
      expect(airtag.anomIsBle, isTrue);
      expect(airtag.anomIsFlood, isFalse);
      expect(airtag.anomHeadline, 'FIND MY DEVICE'); // ambient, not a tracker threat
      expect(airtag.anomBadge, 'nearby');
      expect(airtag.anomIsHot, isFalse); // ambient, never a red alert
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `cd mobile-app && flutter test test/protocol_test.dart`
Expected: FAIL — `anomHeadline` is still `'FIND MY TRACKER'`, `anomBadge` is still `'ble tracker'`.

- [ ] **Step 3: Reframe the copy**

In `mobile-app/lib/models/observation.dart`, in `anomHeadline`, replace lines 163-164:

```dart
      case AnomSubtype.bleAirtag:
        return 'FIND MY TRACKER';
```

with:

```dart
      case AnomSubtype.bleAirtag:
        return 'FIND MY DEVICE'; // ambient presence, not a tracker threat — see anomBadge
```

In `anomBadge`, replace lines 189-190:

```dart
      case AnomSubtype.bleAirtag:
        return 'ble tracker';
```

with:

```dart
      case AnomSubtype.bleAirtag:
        return 'nearby';
```

- [ ] **Step 4: Run the test to verify it passes**

Run: `cd mobile-app && flutter test test/protocol_test.dart`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add mobile-app/lib/models/observation.dart mobile-app/test/protocol_test.dart
git commit -m "feat(app): reframe Find My copy from threat to ambient

FIND MY TRACKER -> FIND MY DEVICE, badge 'ble tracker' -> 'nearby'.
Presence-only language; no claim of tracking or attribution.

Co-Authored-By: Claude Opus 4.8 <noreply@anthropic.com>"
```

---

### Task 3: App service — route Find My to an ambient presence count, not the threat stream

**Files:**
- Modify: `mobile-app/lib/services/ble_service.dart` — add presence map + `findMyNearby` + `now` seam; extract per-observation routing into a `@visibleForTesting ingest`; guard `_logAlert` against `bleAirtag`; clear the map in `disconnect`.
- Test: `mobile-app/test/ble_service_test.dart` (create)

**Interfaces:**
- Consumes: `Observation` (`kind`, `anomKind`, `isPeer`, `macString`), `AnomSubtype.bleAirtag`, `decodeTlv` (in the test).
- Produces:
  - `void ingest(Observation o)` — `@visibleForTesting`; routes one observation exactly as the scan-stream loop does.
  - `int get findMyNearby` — count of distinct Find My addresses seen within the TTL (reaps stale entries on read).
  - `DateTime Function() now` — `@visibleForTesting` clock seam (default `DateTime.now`), used for presence timestamps and TTL.

- [ ] **Step 1: Write the failing test**

Create `mobile-app/test/ble_service_test.dart`:

```dart
// Coverage for the Find My ambient-demotion routing in BleService:
//  - a Find My (bleAirtag) sighting is NOT added to the threat-alert stream;
//  - it IS counted by findMyNearby;
//  - a non-Find-My anomaly (Flipper) still lands in the alert stream;
//  - presence entries older than the TTL drop out of the count.
// Uses the injectable `now` seam and the `ingest` test hook so nothing touches BLE.
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/models/observation.dart';
import 'package:bee_queen/protocol/tlv.dart';
import 'package:bee_queen/services/ble_service.dart';

// Build a decoded BLE-anomaly Observation (TLV_ANOM, subtype 5=airtag / 6=flipper),
// mirroring the byte layout used in protocol_test.dart.
Observation bleAnom(int subtype) => decodeTlv(
      Uint8List.fromList([
        0x06, 0x0C, //
        0x11, 0x22, 0x33, 0x44, 0x55, subtype, // BLE device MAC (last byte varies the address)
        0x00, 0x00, // flags 0
        0x00, // channel 0
        0xC0, // rssi -64
        subtype, //
        0x00, //
      ]),
      0,
    ).obs!;

void main() {
  late BleService bee;
  late DateTime clock;

  setUp(() {
    bee = BleService();
    clock = DateTime(2026, 1, 1, 12, 0, 0);
    bee.now = () => clock;
  });

  test('Find My sighting is counted ambiently, not added to the threat stream', () {
    bee.ingest(bleAnom(5)); // airtag
    expect(bee.alerts, isEmpty);
    expect(bee.findMyNearby, 1);
  });

  test('a non-Find-My anomaly still lands in the threat stream', () {
    bee.ingest(bleAnom(6)); // flipper
    expect(bee.alerts.length, 1);
    expect(bee.findMyNearby, 0);
  });

  test('presence entries expire from the count after the TTL', () {
    bee.ingest(bleAnom(5));
    expect(bee.findMyNearby, 1);
    clock = clock.add(const Duration(minutes: 3)); // past the 2-minute TTL
    expect(bee.findMyNearby, 0);
  });
}
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `cd mobile-app && flutter test test/ble_service_test.dart`
Expected: FAIL — `ingest`, `findMyNearby`, and `now` don't exist yet.

- [ ] **Step 3: Add the presence map, seam, and routing**

In `mobile-app/lib/services/ble_service.dart`:

(a) Ensure the file imports the annotation. If not already present, add near the other imports:
```dart
import 'package:flutter/foundation.dart' show visibleForTesting;
```

(b) Near the `_alerts` declaration (around line 162), add the presence map and seam:
```dart
  // Apple Find My devices are detection-only/ambient (they rotate their address and can't be
  // correlated or attributed), so they never enter the threat-alert stream. We keep a short-TTL
  // map of the addresses seen so the dashboard can show an approximate nearby-count.
  static const _findMyTtl = Duration(minutes: 2);
  final Map<String, DateTime> _findMy = {};

  /// Approximate count of Apple Find My devices seen within [_findMyTtl]. Reaps stale entries on
  /// read. Approximate by nature: a single device rotates its address, so it can be over-counted.
  int get findMyNearby {
    final cut = now().subtract(_findMyTtl);
    _findMy.removeWhere((_, t) => t.isBefore(cut));
    return _findMy.length;
  }

  /// Clock seam so presence/TTL are testable without real time. Defaults to wall-clock.
  @visibleForTesting
  DateTime Function() now = DateTime.now;
```

(c) Extract the per-observation routing. Replace the loop body inside `_onScanStream` (lines 517-533):
```dart
    for (final o in res.batch.observations) {
      if (o.kind == ObsKind.shadow) {
        _shadows[o.macString] = o;
        ShadowAlerts.instance.onShadow(o);
        continue; // shadows live in their own table, not the scan tables or alert log
      }
      if (o.isPeer) {
        final p = _peers.putIfAbsent(o.originId, () => PeerState(o.originId));
        p.obs['${o.kind.name}:${o.macString}'] = o;
        p.recordCount++;
        p.lastSeen = DateTime.now();
      } else {
        _obs['${o.kind.name}:${o.macString}'] = o;
      }
      if (o.kind == ObsKind.anomaly) _logAlert(o); // history survives MAC-dedup (local + peer)
      if (o.kind == ObsKind.csiEvent) _recordMotion(o); // trip the CSI motion wire
    }
```
with a call to a new method:
```dart
    for (final o in res.batch.observations) {
      ingest(o);
    }
```

(d) Add the `ingest` method (place it right after `_onScanStream`, or near `_logAlert`). This preserves the exact prior routing, and adds the Find My branch:
```dart
  /// Route one observation from the scan stream. Exposed for tests; production drives it from
  /// [_onScanStream]. Shadows go to their own table; Find My anomalies feed the ambient
  /// nearby-count; every other anomaly lands in the threat-alert log.
  @visibleForTesting
  void ingest(Observation o) {
    if (o.kind == ObsKind.shadow) {
      _shadows[o.macString] = o;
      ShadowAlerts.instance.onShadow(o);
      return; // shadows live in their own table, not the scan tables or alert log
    }
    if (o.isPeer) {
      final p = _peers.putIfAbsent(o.originId, () => PeerState(o.originId));
      p.obs['${o.kind.name}:${o.macString}'] = o;
      p.recordCount++;
      p.lastSeen = DateTime.now();
    } else {
      _obs['${o.kind.name}:${o.macString}'] = o;
    }
    if (o.kind == ObsKind.anomaly) {
      if (o.anomKind == AnomSubtype.bleAirtag) {
        _findMy[o.macString] = now(); // ambient presence, never a threat alert
      } else {
        _logAlert(o); // history survives MAC-dedup (local + peer)
      }
    }
    if (o.kind == ObsKind.csiEvent) _recordMotion(o); // trip the CSI motion wire
  }
```

(e) Clear the presence map on disconnect. In `disconnect()`, after `_alerts.clear();` (line 422), add:
```dart
    _findMy.clear();
```

- [ ] **Step 4: Run the test to verify it passes**

Run: `cd mobile-app && flutter test test/ble_service_test.dart`
Expected: PASS (all 3 tests).

- [ ] **Step 5: Run the full app test suite to confirm no regressions**

Run: `cd mobile-app && flutter test`
Expected: PASS (all suites, including the updated `protocol_test.dart`).

- [ ] **Step 6: Commit**

```bash
git add mobile-app/lib/services/ble_service.dart mobile-app/test/ble_service_test.dart
git commit -m "feat(app): route Find My to an ambient count, not the threat stream

bleAirtag anomalies now feed a short-TTL presence map (findMyNearby)
instead of _logAlert. Extracts the scan-stream routing into a testable
ingest() seam and adds a clock seam for the TTL.

Co-Authored-By: Claude Opus 4.8 <noreply@anthropic.com>"
```

---

### Task 4: App UI — show the ambient "Find My nearby: N" readout on the alerts dashboard

**Files:**
- Modify: `mobile-app/lib/main.dart` — `_AlertsDashboardState.build` (lines 1223-1293); add a `findMyReadout` text helper.
- Test: `mobile-app/test/main_test.dart` — unit-test the readout-text helper.

**Interfaces:**
- Consumes: `bee.findMyNearby` (from Task 3).
- Produces: a top-level pure function `String findMyReadout(int n)` returning `'Find My nearby: none'` when `n == 0`, else `'Find My nearby: $n'`. Rendered as a muted line, always present (even when the threat list is empty), with an approximate-count note.

- [ ] **Step 1: Write the failing test**

In `mobile-app/test/main_test.dart`, add (import `package:bee_queen/main.dart` at the top if not already imported):

```dart
  group('findMyReadout', () {
    test('zero reads as none', () {
      expect(findMyReadout(0), 'Find My nearby: none');
    });
    test('non-zero shows the count', () {
      expect(findMyReadout(3), 'Find My nearby: 3');
    });
  });
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `cd mobile-app && flutter test test/main_test.dart`
Expected: FAIL — `findMyReadout` is undefined.

- [ ] **Step 3: Add the readout helper**

In `mobile-app/lib/main.dart`, add a top-level function near the other top-level helpers (above `_AlertsDashboard`):

```dart
// Ambient Find My presence line for the alerts dashboard. Presence-only and deliberately plain —
// Find My devices are detection-only (see BleService.findMyNearby), never a threat.
String findMyReadout(int n) => n == 0 ? 'Find My nearby: none' : 'Find My nearby: $n';
```

- [ ] **Step 4: Render the readout in the dashboard build**

In `mobile-app/lib/main.dart`, replace the `build` body of `_AlertsDashboardState` (the `body: ListenableBuilder(...)` at lines 1234-1291) so the readout is always shown, then either the empty-state or the summary+categories. Replace from `body: ListenableBuilder(` through its closing `),` (just before the `);` that closes the `Scaffold`) with:

```dart
      body: ListenableBuilder(
        listenable: bee,
        builder: (context, _) {
          final alerts = bee.alerts;
          final findMy = _findMyLine(bee.findMyNearby);
          if (alerts.isEmpty) {
            return ListView(
              padding: const EdgeInsets.fromLTRB(14, 12, 14, 20),
              children: [
                findMy,
                const Padding(
                  padding: EdgeInsets.all(32),
                  child: Text(
                    'No threats detected.\n\nDeauth floods and rogue gear land here automatically.',
                    textAlign: TextAlign.center,
                    style: TextStyle(fontSize: 11.5, height: 1.6, color: _muted),
                  ),
                ),
              ],
            );
          }
          // Collapse the append-only history into one bucket per threat type, each sorted
          // newest-first. The dashboard then shows a handful of category cards instead of the
          // raw stream; tap a card to expand its individual detections.
          final groups = <AnomSubtype?, List<AlertEntry>>{};
          for (final a in alerts) {
            (groups[a.obs.anomKind] ??= []).add(a);
          }
          final cats = groups.entries.toList();
          for (final e in cats) {
            e.value.sort((x, y) => x.ageSeconds.compareTo(y.ageSeconds));
          }
          // Hottest categories on top, then whichever fired most recently.
          cats.sort((a, b) {
            final ah = a.value.first.obs.anomIsHot, bh = b.value.first.obs.anomIsHot;
            if (ah != bh) return ah ? -1 : 1;
            return a.value.first.ageSeconds.compareTo(b.value.first.ageSeconds);
          });

          final channels = alerts.map((a) => a.obs.channel).toSet()
            ..removeWhere((c) => c == 0);
          // Rogue gear sniffed nearby (pwnagotchi/pineapple/karma) vs deauth-style floods.
          final devices = alerts.where((a) => !a.obs.anomIsFlood).length;
          return ListView(
            padding: const EdgeInsets.fromLTRB(14, 12, 14, 20),
            children: [
              findMy,
              Row(
                children: [
                  Expanded(child: _summary('DETECTIONS', '${alerts.length}', _red)),
                  const SizedBox(width: 10),
                  Expanded(
                      child: _summary('CHANNELS HIT',
                          channels.isEmpty ? '—' : channels.join(' '), _amber)),
                  const SizedBox(width: 10),
                  Expanded(child: _summary('GEAR NEARBY', '$devices', _orange)),
                ],
              ),
              const SizedBox(height: 16),
              for (final e in cats) _categoryCard(e.key, e.value),
            ],
          );
        },
      ),
```

Then add the `_findMyLine` widget helper inside `_AlertsDashboardState` (near `_summary`):

```dart
  // Ambient, non-threat Find My line — muted, no severity tint, with an honesty note that the
  // count is approximate because Find My devices rotate their address.
  Widget _findMyLine(int n) => Padding(
        padding: const EdgeInsets.only(bottom: 12),
        child: Row(
          children: [
            const Icon(Icons.bluetooth_searching, size: 13, color: _muted),
            const SizedBox(width: 6),
            Expanded(
              child: Text(
                '${findMyReadout(n)}  ·  approximate (addresses rotate)',
                style: const TextStyle(fontSize: 10, letterSpacing: 0.3, color: _muted),
              ),
            ),
          ],
        ),
      );
```

- [ ] **Step 5: Run the test to verify it passes**

Run: `cd mobile-app && flutter test test/main_test.dart`
Expected: PASS.

- [ ] **Step 6: Confirm the app still compiles/analyzes clean**

Run: `cd mobile-app && flutter analyze`
Expected: no new errors (pre-existing warnings, if any, unchanged).

- [ ] **Step 7: Commit**

```bash
git add mobile-app/lib/main.dart mobile-app/test/main_test.dart
git commit -m "feat(app): ambient Find My nearby readout on the alerts dashboard

A muted, always-present 'Find My nearby: N' line (approximate — addresses
rotate), separate from the threat categories. Shows even when the threat
list is empty.

Co-Authored-By: Claude Opus 4.8 <noreply@anthropic.com>"
```

---

### Task 5: Docs — reflect Find My as ambient detection, not a tracked threat

**Files:**
- Modify: `docs/ARCHITECTURE.md` — the anomaly/TLV_ANOM subtype section describing `ANOM_BLE_AIRTAG`.
- Modify: `docs/PROTOCOL.md` — same, if it enumerates the BLE anomaly subtypes.
- Modify: `README.md`, `firmware/README.md`, `mobile-app/README.md` — any "Find My tracker detection / alert" feature language.
- Modify: `tools/bee_test_beacon/README.md` — note `SIG_AIRTAG` exercises ambient detection, not a threat alert.

**Note:** These are documentation edits with no test. Fold all doc updates into one commit. Before editing, grep each file for `AIRTAG` / `Find My` / `FIND MY TRACKER` and update only the descriptions — do NOT change any wire values, enum numbers, or byte layouts (the contract is unchanged).

- [ ] **Step 1: Find every doc reference**

Run: `cd "$(git rev-parse --show-toplevel)" && grep -rniE 'airtag|find my|find-my' docs README.md firmware/README.md mobile-app/README.md tools/bee_test_beacon/README.md`
Expected: a list of lines to review.

- [ ] **Step 2: Update the descriptions**

For each hit, revise the prose so it states: BEE **detects** Apple Find My devices and shows an **approximate ambient count**; it is **excluded from the persistence engine** and is **not a threat alert**; it makes **no claim** to identify a specific tag, distinguish the operator's own devices from a stranger's, or determine that any device is following the operator. Leave `ANOM_BLE_AIRTAG = 5` and all wire/byte details untouched (state explicitly that the wire value is unchanged if the doc lists it).

- [ ] **Step 3: Verify no wire-contract text changed**

Run: `cd "$(git rev-parse --show-toplevel)" && git diff docs README.md firmware/README.md mobile-app/README.md tools/bee_test_beacon/README.md`
Confirm the diff only touches prose descriptions — no enum numbers, TLV lengths, or byte offsets.

- [ ] **Step 4: Commit**

```bash
git add docs/ARCHITECTURE.md docs/PROTOCOL.md README.md firmware/README.md mobile-app/README.md tools/bee_test_beacon/README.md
git commit -m "docs: Find My is ambient detection, not a tracked threat

Update descriptions across architecture/protocol/READMEs and the beacon
tool to state Find My is detection-only (approximate ambient count),
excluded from the persistence engine, with no attribution/tracking claim.
Wire vocabulary unchanged.

Co-Authored-By: Claude Opus 4.8 <noreply@anthropic.com>"
```

---

## Notes for the executor

- Tasks 2, 3, 4 are app-only and independent enough to review separately, but 4 depends on `findMyNearby` from 3, and 2's copy is what the raw device lists show. Execute in order 1→5.
- Some docs named in Task 5 may not currently exist in the working tree (the repo snapshot shows several `docs/*.md` staged for deletion). If a file is absent, skip it and note the skip — do not recreate it.
- After all tasks: the whole-branch review, then finishing-a-development-branch. On-device verification (build the APK, `adb install`, confirm the readout and that Find My no longer streams as a threat) is optional and requires care — do NOT open a serial monitor on COM14.
