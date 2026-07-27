# CYT / Shadow-Detection Rollback for DEFCON — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Hide the persistence ("Shadow Detection" / CYT-lite) engine and the ambient Find My readout from the DEFCON launch build behind one compile-time flag per side, leaving all code in the tree.

**Architecture:** App gets a single `const bool kShadowEnabled = false;`; every user-facing CYT hook is guarded on it. Firmware de-registers `mod_persist` from the module table (two commented lines). The foreground service that keeps the BLE link alive is decoupled and stays live. Re-enabling later = flip the bool + uncomment the two firmware lines.

**Tech Stack:** Flutter/Dart (mobile-app), ESP-IDF/Arduino C++ (firmware), `flutter_test`, host g++ unit tests.

**Spec:** `docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md`

## Global Constraints

- Rollback style is **hide behind a flag**, never delete. No source files under `firmware/src/mod/persist/`, `mobile-app/lib/screens/shadow_screen.dart`, or `mobile-app/lib/services/shadow_alerts.dart` are deleted or gutted.
- The foreground service (`startBackgroundService` / `stopBackgroundService` and their plumbing in `shadow_alerts.dart`) MUST keep firing on connect/disconnect regardless of the flag. Do not gate it.
- App flag is a single compile-time `const bool kShadowEnabled` in `mobile-app/lib/feature_flags.dart`. Do not introduce a runtime/settings toggle.
- Bottom-nav fixed index scheme is preserved: 0 HIVE, 1 SWARM, 2 RECON, 3 SHADOW, 4 CHAT, 5 SETTINGS. SHADOW (index 3) becomes unreachable when the flag is off; no renumbering.
- Do NOT `git revert` the CYT commits — it would also resurrect the deauth/HID removal. Roll back via the flag mechanism only.
- Verify the live app via `adb` screenshots only — never open the pio serial monitor (it resets the S3 and drops the BLE link).
- Existing shadow tests must keep compiling and passing (they exercise gated code directly, not through the flag).

---

### Task 1: Firmware — de-register `mod_persist`

**Files:**
- Modify: `firmware/src/core/registry.cpp:20` and `:32`
- Test: `firmware/test/host/run.sh` (existing persist host tests)

**Interfaces:**
- Consumes: nothing.
- Produces: a firmware build in which `mod_persist` is never inited/started, so `OBS_SHADOW` is never emitted onto the bus or gossip.

- [ ] **Step 1: Comment out the `extern` declaration**

In `firmware/src/core/registry.cpp`, change line 20 from:

```cpp
extern const bee_module_t mod_persist;     // mod/persist
```

to:

```cpp
// CYT ROLLBACK (DEFCON): persistence/shadow engine de-registered for launch. Code stays in
// mod/persist/; re-enable by uncommenting this line and the s_modules[] entry below.
// See docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md
// extern const bee_module_t mod_persist;     // mod/persist
```

- [ ] **Step 2: Comment out the module-table entry**

In the same file, change the `s_modules[]` entry (line 32) from:

```cpp
  &mod_persist,      // consumer+producer: bus → persistence engine → OBS_SHADOW (shadow detection)
```

to:

```cpp
  // CYT ROLLBACK (DEFCON): re-enable with the extern above.
  // &mod_persist,      // consumer+producer: bus → persistence engine → OBS_SHADOW (shadow detection)
```

- [ ] **Step 3: Run the persist host tests to confirm the engine itself is untouched**

Run: `bash firmware/test/host/run.sh`
Expected: PASS — the persist unit tests compile and pass. They test `mod/persist` internals directly and do not depend on registration, so de-registering must not affect them. If the harness reports the persist suite green, the change is isolated correctly.

- [ ] **Step 4: Commit**

```bash
git add firmware/src/core/registry.cpp
git commit -m "feat(persist): de-register mod_persist for DEFCON launch build

Persistence/shadow engine no longer inited/started, so no OBS_SHADOW is
emitted. mod/persist/ source stays in the tree; re-enable by uncommenting
the two registry lines. See CYT rollback spec.

Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>"
```

---

### Task 2: App — feature flag + bottom-nav gating

**Files:**
- Create: `mobile-app/lib/feature_flags.dart`
- Modify: `mobile-app/lib/main.dart` (add `bottomNavItems()` top-level fn near `_BottomNav` ~:452; rewrite the `Row(children: [...])` at :498–507 to build from it; add import)
- Test: `mobile-app/test/nav_test.dart` (new)

**Interfaces:**
- Consumes: nothing.
- Produces:
  - `const bool kShadowEnabled` (in `feature_flags.dart`).
  - `List<({String label, int index, bool needsLink})> bottomNavItems()` (top-level in `main.dart`) — the nav entries for the current build; includes SHADOW only when `kShadowEnabled`.

- [ ] **Step 1: Write the failing test**

Create `mobile-app/test/nav_test.dart`:

```dart
// Guards the DEFCON launch contract: the SHADOW tab is hidden while kShadowEnabled is off,
// and the fixed nav index scheme is preserved so re-enabling is a pure flag flip.
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/feature_flags.dart';
import 'package:bee_queen/main.dart';

void main() {
  test('kShadowEnabled is off for the launch build', () {
    expect(kShadowEnabled, isFalse);
  });

  group('bottomNavItems', () {
    test('omits SHADOW when the shadow feature is disabled', () {
      final labels = bottomNavItems().map((e) => e.label).toList();
      expect(labels.contains('SHADOW'), isFalse);
      expect(labels, ['HIVE', 'SWARM', 'RECON', 'CHAT', 'SETTINGS']);
    });

    test('keeps the fixed index scheme (SETTINGS stays 5)', () {
      final settings = bottomNavItems().firstWhere((e) => e.label == 'SETTINGS');
      expect(settings.index, 5);
    });
  });
}
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `cd mobile-app && flutter test test/nav_test.dart`
Expected: FAIL — `feature_flags.dart` and `bottomNavItems` do not exist yet ("Target of URI doesn't exist" / "bottomNavItems isn't defined").

- [ ] **Step 3: Create the flag file**

Create `mobile-app/lib/feature_flags.dart`:

```dart
/// Master switch for the persistence / "Shadow Detection" (CYT-lite) feature and the ambient
/// Find My readout. Off for the DEFCON launch build; flip to true to restore the SHADOW tab,
/// the Find My readout, and shadow alert delivery. Pair with re-registering mod_persist in the
/// firmware (firmware/src/core/registry.cpp).
/// See docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md
const bool kShadowEnabled = false;
```

- [ ] **Step 4: Add the import to `main.dart`**

At the top of `mobile-app/lib/main.dart`, alongside the other project imports (near the `import 'screens/shadow_screen.dart';` line ~:23), add:

```dart
import 'feature_flags.dart';
```

- [ ] **Step 5: Add the `bottomNavItems()` top-level function**

Immediately above `class _BottomNav extends StatelessWidget {` (~:452) in `main.dart`, add:

```dart
// Bottom-nav entries for the current build. SHADOW appears only when the shadow feature is
// enabled (kShadowEnabled); it is hidden for the DEFCON launch build. The remaining entries
// keep their original fixed indices so the body switch and re-enabling stay stable.
List<({String label, int index, bool needsLink})> bottomNavItems() => [
      (label: 'HIVE', index: 0, needsLink: false),
      (label: 'SWARM', index: 1, needsLink: true),
      (label: 'RECON', index: 2, needsLink: true),
      if (kShadowEnabled) (label: 'SHADOW', index: 3, needsLink: true),
      (label: 'CHAT', index: 4, needsLink: true),
      (label: 'SETTINGS', index: 5, needsLink: false),
    ];
```

- [ ] **Step 6: Rewrite the nav `Row` to build from the list**

In `_BottomNav.build`, replace the hard-coded `Row(children: [...])` (the six `item(...)` calls at ~:498–507) with:

```dart
      child: Row(
        children: [
          for (final e in bottomNavItems())
            item(e.label, e.index, live: e.needsLink ? connected : true),
        ],
      ),
```

Leave the local `item(...)` closure (~:465–490) exactly as-is. Leave the body `switch` in `_QueenHomeState.build` (the `3 => const ShadowScreen()` arm, ~:396) untouched — it stays referenced so the `shadow_screen.dart` import remains live, and index 3 is simply never emitted by the nav while the flag is off.

- [ ] **Step 7: Run the test to verify it passes**

Run: `cd mobile-app && flutter test test/nav_test.dart`
Expected: PASS — all three cases green.

- [ ] **Step 8: Confirm the whole app still analyzes clean**

Run: `cd mobile-app && flutter analyze`
Expected: No new issues (no "unused import" for `shadow_screen.dart` — it is still referenced by the untouched switch arm).

- [ ] **Step 9: Commit**

```bash
git add mobile-app/lib/feature_flags.dart mobile-app/lib/main.dart mobile-app/test/nav_test.dart
git commit -m "feat(app): kShadowEnabled flag + hide SHADOW tab for DEFCON

Single compile-time flag; bottomNavItems() drops the SHADOW entry when it
is off. Fixed nav indices preserved. See CYT rollback spec.

Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>"
```

---

### Task 3: App — gate shadow + Find My ingest in `BleService`

**Files:**
- Modify: `mobile-app/lib/services/ble_service.dart` (add import; `ingest()` shadow branch ~:557–561 and Find My branch ~:570–576)
- Test: `mobile-app/test/ble_service_test.dart` (add cases to the existing file)

**Interfaces:**
- Consumes: `kShadowEnabled` from `feature_flags.dart`; the existing `@visibleForTesting void ingest(Observation o)` seam and `findMyNearby` getter.
- Produces: `ingest()` that, with the flag off, drops both `ObsKind.shadow` observations (no `_shadows` entry, no `ShadowAlerts.onShadow` call) and `AnomSubtype.bleAirtag` anomalies (no `_findMy` entry, and crucially not logged as a threat).

- [ ] **Step 1: Write the failing tests**

Add to `mobile-app/test/ble_service_test.dart` (inside `void main() { ... }`, following the existing structure — reuse whatever `BleService` construction and `Observation` builders the file already uses for its ingest tests):

```dart
  group('CYT rollback: ingest gating (kShadowEnabled off)', () {
    test('a shadow observation is dropped — not stored, no alert', () {
      final svc = BleService();
      svc.ingest(Observation.shadow(
        mac: 'AA:BB:CC:DD:EE:FF',
        tier: PersistTier.tracker,
        windows: 4,
        locations: 2,
        score: 200,
        rssi: -50,
      ));
      expect(svc.shadows, isEmpty);
      expect(svc.alerts, isEmpty);
    });

    test('a Find My anomaly is dropped — not counted, not logged as a threat', () {
      final svc = BleService();
      svc.ingest(Observation.anomaly(
        mac: '11:22:33:44:55:66',
        subtype: AnomSubtype.bleAirtag,
        rssi: -60,
      ));
      expect(svc.findMyNearby, 0);
      expect(svc.alerts, isEmpty);
    });
  });
```

Note: match the real `Observation` constructors/factories in `mobile-app/lib/models/observation.dart` and the getters (`shadows`, `alerts`, `findMyNearby`) already used elsewhere in this test file. If a shadow/anomaly builder differs, adapt the call to the existing one rather than inventing a new factory.

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cd mobile-app && flutter test test/ble_service_test.dart`
Expected: FAIL — with the current ungated `ingest`, the shadow obs lands in `_shadows` (so `shadows` is non-empty) and the airtag obs lands in `_findMy` (so `findMyNearby` == 1).

- [ ] **Step 3: Add the import**

At the top of `mobile-app/lib/services/ble_service.dart`, alongside `import 'shadow_alerts.dart';` (~:18), add:

```dart
import '../feature_flags.dart';
```

- [ ] **Step 4: Gate the shadow branch**

In `ingest()`, replace the shadow block (~:557–561):

```dart
    if (o.kind == ObsKind.shadow) {
      _shadows[o.macString] = o;
      ShadowAlerts.instance.onShadow(o);
      return; // shadows live in their own table, not the scan tables or alert log
    }
```

with:

```dart
    if (o.kind == ObsKind.shadow) {
      // CYT ROLLBACK (DEFCON): shadow detection hidden behind kShadowEnabled. Firmware no
      // longer emits OBS_SHADOW, but drop defensively so a stray record never surfaces.
      if (kShadowEnabled) {
        _shadows[o.macString] = o;
        ShadowAlerts.instance.onShadow(o);
      }
      return; // shadows live in their own table, not the scan tables or alert log
    }
```

- [ ] **Step 5: Gate the Find My branch**

In `ingest()`, replace the anomaly block (~:570–576):

```dart
    if (o.kind == ObsKind.anomaly) {
      if (o.anomKind == AnomSubtype.bleAirtag) {
        _findMy[o.macString] = now(); // ambient presence, never a threat alert
      } else {
        _logAlert(o); // history survives MAC-dedup (local + peer)
      }
    }
```

with:

```dart
    if (o.kind == ObsKind.anomaly) {
      if (o.anomKind == AnomSubtype.bleAirtag) {
        // CYT ROLLBACK (DEFCON): ambient Find My hidden behind kShadowEnabled. When off, drop
        // it entirely — it must NOT fall through to _logAlert and reappear as a threat.
        if (kShadowEnabled) _findMy[o.macString] = now();
      } else {
        _logAlert(o); // history survives MAC-dedup (local + peer)
      }
    }
```

- [ ] **Step 6: Run the tests to verify they pass**

Run: `cd mobile-app && flutter test test/ble_service_test.dart`
Expected: PASS — both new cases green, and the file's existing ingest tests still pass.

- [ ] **Step 7: Commit**

```bash
git add mobile-app/lib/services/ble_service.dart mobile-app/test/ble_service_test.dart
git commit -m "feat(app): gate shadow + Find My ingest behind kShadowEnabled

With the flag off, shadow observations and Find My anomalies are dropped
in ingest() — Find My explicitly not routed to the threat log. See CYT
rollback spec.

Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>"
```

---

### Task 4: App — gate remaining UI + `ShadowAlerts.init()`

**Files:**
- Modify: `mobile-app/lib/main.dart` — `ShadowAlerts.instance.init()` call (~:48); Find My line in `_AlertsDashboardState.build` (~:1242); settings ALERTS section (~:2749–2751)
- Test: verified by `flutter analyze` + `flutter test` (full suite) + manual adb smoke — see steps.

**Interfaces:**
- Consumes: `kShadowEnabled`; existing `_findMyLine`, `findMyReadout`, `_alertsCard`, `_sectionLabel`, `ShadowAlerts.instance.init()` (all left defined, only their call sites are guarded).
- Produces: a launch build whose alerts dashboard shows no Find My line, whose settings shows no ALERTS section, and which never creates the `bee_shadow` notification channel or requests POST_NOTIFICATIONS at startup.

- [ ] **Step 1: Gate the startup `init()` call**

In `main()`, replace the shadow init line (~:48):

```dart
  unawaited(ShadowAlerts.instance.init().catchError((_) {}));
```

with:

```dart
  // CYT ROLLBACK (DEFCON): the shadow notification channel + POST_NOTIFICATIONS prompt only
  // exist to serve shadow alerts, which are hidden. The foreground service is independent
  // (BleService starts it directly) and is unaffected.
  if (kShadowEnabled) {
    unawaited(ShadowAlerts.instance.init().catchError((_) {}));
  }
```

Leave the `await restoreDiscreetPreference();` line below it untouched — it is a harmless pref read with no UI when the flag is off, and it keeps `main_test.dart`'s restore tests meaningful.

- [ ] **Step 2: Gate the Find My line on the alerts dashboard**

In `_AlertsDashboardState.build` (~:1242), replace:

```dart
          final findMy = _findMyLine(bee.findMyNearby);
```

with:

```dart
          // CYT ROLLBACK (DEFCON): ambient Find My readout hidden behind kShadowEnabled.
          final Widget findMy =
              kShadowEnabled ? _findMyLine(bee.findMyNearby) : const SizedBox.shrink();
```

Both existing usages of `findMy` (in the empty-state list ~:1247 and the populated list ~:1284) then render nothing when the flag is off. Leave `_findMyLine` and `findMyReadout` defined — `main_test.dart` tests `findMyReadout` directly.

- [ ] **Step 3: Gate the settings ALERTS section**

In the settings screen build list, replace the three lines (~:2749–2751):

```dart
                _sectionLabel('ALERTS'),
                _alertsCard(),
                const SizedBox(height: 18),
```

with:

```dart
                // CYT ROLLBACK (DEFCON): the DISCREET ALERTS toggle only gates shadow alert
                // delivery, which is hidden — so the whole ALERTS section is hidden with it.
                if (kShadowEnabled) ...[
                  _sectionLabel('ALERTS'),
                  _alertsCard(),
                  const SizedBox(height: 18),
                ],
```

Leave `_alertsCard()` defined.

- [ ] **Step 4: Analyze and run the full suite**

Run: `cd mobile-app && flutter analyze`
Expected: no new issues. (`_findMyLine`, `findMyReadout`, `_alertsCard`, and `ShadowAlerts.init` remain referenced — by the guarded branches and by existing tests — so no "unused" warnings.)

Run: `cd mobile-app && flutter test`
Expected: PASS — the entire suite, including the pre-existing shadow tests (`shadow_alerts_test.dart`, `main_test.dart`, `protocol_test.dart`) and the new `nav_test.dart` / `ble_service_test.dart` cases.

- [ ] **Step 5: Manual smoke on device (adb screenshots only)**

Build and install the app on the connected device, then capture screenshots with `adb exec-out screencap -p > shot.png` (never open the pio serial monitor — it resets the S3). Confirm:
- Bottom nav reads HIVE / SWARM / RECON / CHAT / SETTINGS — no SHADOW.
- THREAT ALERTS dashboard shows no "Find My nearby" line.
- SETTINGS shows DEVICE & CONNECTION and ABOUT & DIAGNOSTICS but no ALERTS section.
- On connecting a BEE, the background-link notification still appears (foreground service intact).

- [ ] **Step 6: Commit**

```bash
git add mobile-app/lib/main.dart
git commit -m "feat(app): hide Find My readout, ALERTS settings, shadow init for DEFCON

Guarded on kShadowEnabled: alerts-dashboard Find My line, the settings
ALERTS/DISCREET section, and the startup shadow notification-channel init.
Foreground service left untouched. See CYT rollback spec.

Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>"
```

---

### Task 5: Docs — mark Shadow Detection as disabled for launch

**Files:**
- Modify: `mobile-app/README.md`, `firmware/README.md` (feature checklists)

**Interfaces:**
- Consumes: nothing.
- Produces: READMEs that state Shadow Detection / persistence is present-but-disabled for the DEFCON launch build.

- [ ] **Step 1: Update the mobile-app README**

In `mobile-app/README.md`, find the feature/checklist entry for the SHADOW tab / Shadow Detection (search the file for "SHADOW" or "shadow"). Change its checkbox/status to indicate it is built but disabled for launch, and append a pointer, e.g.:

```markdown
- [ ] Shadow Detection (SHADOW tab) — built, **disabled for the DEFCON launch build**
  behind `kShadowEnabled` (see docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md)
```

If no such line exists, add it under the app's feature list. Match the surrounding checklist's exact formatting.

- [ ] **Step 2: Update the firmware README**

In `firmware/README.md`, find the entry for the persistence engine / `mod/persist` / Shadow Detection (search for "persist" or "shadow"). Change its status the same way:

```markdown
- [ ] Persistence engine (mod/persist) — built, **de-registered for the DEFCON launch build**
  (see docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md)
```

Match the surrounding formatting; if the file lists modules in a table, edit the matching row instead.

- [ ] **Step 3: Verify the pointers resolve**

Run: `cd mobile-app && flutter analyze` (sanity — no code changed, should stay clean) and visually confirm both README links point at the real spec path `docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md`.

- [ ] **Step 4: Commit**

```bash
git add mobile-app/README.md firmware/README.md
git commit -m "docs: mark Shadow Detection disabled for the DEFCON launch build

Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>"
```

---

## Self-Review

**Spec coverage:**
- Spec §1 in-scope hides — SHADOW tab (Task 2), Find My readout (Tasks 3+4), shadow alert delivery + DISCREET toggle (Tasks 3+4), `mod_persist` (Task 1). ✓
- Spec §1 out-of-scope (foreground service stays live) — never gated; Global Constraints + Task 4 Step 5 smoke verifies it still fires. ✓
- Spec §2.1 flag + gated hooks table — Tasks 2/3/4 cover every row (nav item, route left referenced, Find My line, discreet row, `init()`, `onShadow`, Find My tracking). ✓
- Spec §2.2 firmware de-register — Task 1. ✓
- Spec §3 ShadowAlerts split — Task 3 gates `onShadow`, Task 4 gates `init()`; foreground methods untouched. ✓
- Spec §4 testing — host tests (Task 1), flag/nav tests (Task 2), ingest tests (Task 3), full suite + adb smoke (Task 4). ✓
- Spec §5 re-enable — flag flip + firmware uncomment, documented in flag comments and Task 1/2. ✓
- Spec §6 docs — Task 5. ✓

**Placeholder scan:** No TBD/TODO/"handle edge cases"; every code step shows the actual code. The one soft spot is Task 3's note to match existing `Observation` builders — flagged explicitly because the exact factory names live in the test file/model and must be matched, not invented. ✓

**Type consistency:** `kShadowEnabled` (bool const) used identically in Tasks 2/3/4. `bottomNavItems()` return record `({String label, int index, bool needsLink})` defined and consumed in Task 2 only. `ingest`, `shadows`, `alerts`, `findMyNearby` are existing symbols, unchanged. ✓
