# Persistence Engine — App (SHADOW tab + alerts) Implementation Plan (Plan B)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Surface the firmware's persistence hits in the Queen app — decode `TLV_SHADOW`, add a `SHADOW` tab ranking shadowing devices by persistence score and confidence tier, and deliver discreet in-the-moment alerts (haptic + local notification) that work while the phone is pocketed.

**Architecture:** `TLV_SHADOW` (0x07) decodes into a new `ObsKind.shadow` `Observation`. `BleService` keeps a deduped shadow table keyed by MAC. A new `SHADOW` tab renders it (tier badges, score bars, Tier-3 collapsed into a muted "ambient" section, reusing the category-collapse pattern from the Threat Alerts dashboard). A `ShadowAlerts` service fires a haptic + local notification on Tier-1/2 headline hits only, with a discreet (vibration-only) mode; an Android foreground service keeps the BLE link alive so alerts arrive backgrounded.

**Tech Stack:** Flutter/Dart, flutter_blue_plus (existing BLE), flutter_local_notifications, flutter_foreground_task, `HapticFeedback` (built into `package:flutter/services.dart`).

## Global Constraints

- `firmware/src/proto/tlv.h` is **authoritative** for the wire format; this app must decode it byte-for-byte. Record shape: `type(1) len(1) value(len)`, values **little-endian**.
- `TLV_SHADOW = 0x07`, value length **15**: `mac[6] rssi(i8) tier(u8) windows(u8) locations(u8) score(u8) first_ms(u32 LE)` — copied verbatim from the shipped firmware (Plan A, Task 5).
- Tier values mirror `persist_tier_t`: `0 = RANDOMIZED`, `1 = STABLE`, `2 = TRACKER`.
- **Tier 3 (RANDOMIZED) must never raise a headline, notification, or vibration** — honesty guard from the spec; it is informational only.
- Unknown/short-but-framed TLV records are consumed and skipped (never crash the parse); truncated records stop the walk. Match the existing `decodeTlv` contract.
- Existing tab indices are fixed: HIVE 0, SWARM 1, RECON 2, CHAT 4, SETTINGS 5. **Index 3 is free** (vacated by STINGER) — `SHADOW` takes it.
- Do not reassign existing `ObsKind` / `TlvType` values; new values append.

---

## File Structure

- Modify: `mobile-app/lib/models/observation.dart` — `ObsKind.shadow`, `PersistTier` enum, shadow fields + display helpers.
- Modify: `mobile-app/lib/protocol/tlv.dart` — `TlvType.shadow` + decode case.
- Modify: `mobile-app/lib/services/ble_service.dart` — deduped shadow table + change notification.
- Create: `mobile-app/lib/services/shadow_alerts.dart` — haptic + local-notification delivery, discreet mode, Tier gating.
- Create: `mobile-app/lib/screens/shadow_screen.dart` — the `SHADOW` tab UI (kept out of the already-large `main.dart`).
- Modify: `mobile-app/lib/main.dart` — nav item at index 3 + route to `ShadowScreen`.
- Modify: `mobile-app/pubspec.yaml` — notification + foreground-service packages.
- Modify: `mobile-app/android/app/src/main/AndroidManifest.xml` — notification/foreground-service permissions + service declaration.
- Modify: `mobile-app/test/protocol_test.dart` — `TLV_SHADOW` decode tests.

---

## Task 1: Decode `TLV_SHADOW` into a shadow Observation

**Files:**
- Modify: `mobile-app/lib/models/observation.dart`
- Modify: `mobile-app/lib/protocol/tlv.dart`
- Test: `mobile-app/test/protocol_test.dart`

**Interfaces:**
- Produces: `ObsKind.shadow`; `enum PersistTier { randomized, stable, tracker }`; `Observation` fields
  `int? shadowTier, shadowWindows, shadowLocations, shadowScore, shadowFirstMs`;
  getters `PersistTier? get tier`, `bool get isShadow`.
- Produces: `TlvType.shadow = 0x07` decoding to that Observation.

- [ ] **Step 1: Write the failing test.** Append to `mobile-app/test/protocol_test.dart`:

```dart
test('TLV_SHADOW decodes a persistence hit', () {
  // type,len, mac[6], rssi, tier, windows, locations, score, first_ms(LE u32)
  final buf = Uint8List.fromList([
    0x07, 15,
    0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
    0xD7,        // rssi -41
    2,           // tier = tracker
    4,           // windows
    2,           // locations
    200,         // score
    0x40, 0xE2, 0x01, 0x00, // first_ms = 123456
  ]);
  final r = decodeTlv(buf, 0);
  expect(r.consumed, 17);
  final o = r.obs!;
  expect(o.kind, ObsKind.shadow);
  expect(o.rssi, -41);
  expect(o.tier, PersistTier.tracker);
  expect(o.shadowWindows, 4);
  expect(o.shadowLocations, 2);
  expect(o.shadowScore, 200);
  expect(o.shadowFirstMs, 123456);
});

test('TLV_SHADOW that is short-but-framed is skipped, not fatal', () {
  final buf = Uint8List.fromList([0x07, 4, 1, 2, 3, 4]);
  final r = decodeTlv(buf, 0);
  expect(r.consumed, 6);
  expect(r.obs, isNull);
});
```

- [ ] **Step 2: Run to verify it fails.**

Run: `cd mobile-app && flutter test test/protocol_test.dart`
Expected: FAIL — `ObsKind.shadow` / `PersistTier` undefined.

- [ ] **Step 3: Extend the model.** In `observation.dart`, add `shadow` to the end of `ObsKind`:

```dart
enum ObsKind { wifiAp, wifiSta, bleDev, port, csiEvent, anomaly, shadow }
```

Add the tier enum near `AnomSubtype`:

```dart
/// persist_tier_t (firmware mod/persist/persist_classify.h) — how trustworthy a device's
/// identifier is for persistence. RANDOMIZED never raises a headline (honesty guard).
enum PersistTier { randomized, stable, tracker }
```

Add fields to `Observation` (alongside `anomSubtype`), plus constructor params:

```dart
  final int? shadowTier;      // PersistTier index
  final int? shadowWindows;   // 5-min windows the device was present in
  final int? shadowLocations; // distinct locations it was seen at
  final int? shadowScore;     // 0..255 persistence score
  final int? shadowFirstMs;   // device's first-seen timestamp (firmware ms)
```

And the helpers:

```dart
  bool get isShadow => kind == ObsKind.shadow;

  PersistTier? get tier => shadowTier == null
      ? null
      : PersistTier.values[shadowTier!.clamp(0, PersistTier.values.length - 1)];

  /// Headline for the SHADOW tab. Deliberately hedged — this reports persistence, not proof.
  String get shadowHeadline {
    switch (tier) {
      case PersistTier.tracker:   return 'TRACKER SHADOWING YOU';
      case PersistTier.stable:    return 'DEVICE SHADOWING YOU';
      case PersistTier.randomized:
      case null:                  return 'AMBIENT DEVICE';
    }
  }

  String get tierBadge {
    switch (tier) {
      case PersistTier.tracker:   return 'tracker';
      case PersistTier.stable:    return 'stable id';
      case PersistTier.randomized:
      case null:                  return 'randomized';
    }
  }

  /// Only stable-identifier and tracker hits are trustworthy enough to alarm on.
  bool get shadowIsHeadline =>
      isShadow && (tier == PersistTier.stable || tier == PersistTier.tracker);
```

- [ ] **Step 4: Add the decoder.** In `tlv.dart`, add to `TlvType`:

```dart
  static const shadow = 0x07; // mac[6] rssi(i8) tier windows locations score first_ms(u32)
```

Add a `case` before `default:` in `decodeTlv`:

```dart
    case TlvType.shadow:
      if (len < 15) return TlvRecord(total); // malformed-but-framed → skip
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.shadow,
            mac: mac6(),
            rssi: _i8(buf[v + 6]),
            shadowTier: buf[v + 7],
            shadowWindows: buf[v + 8],
            shadowLocations: buf[v + 9],
            shadowScore: buf[v + 10],
            shadowFirstMs: buf[v + 11] |
                (buf[v + 12] << 8) |
                (buf[v + 13] << 16) |
                (buf[v + 14] << 24),
            originId: origin,
          ));
```

- [ ] **Step 5: Run to verify it passes.**

Run: `cd mobile-app && flutter test test/protocol_test.dart`
Expected: PASS (both new tests, plus the existing suite still green).

- [ ] **Step 6: Commit.**

```bash
git add mobile-app/lib/models/observation.dart mobile-app/lib/protocol/tlv.dart mobile-app/test/protocol_test.dart
git commit -m "feat(app): decode TLV_SHADOW into ObsKind.shadow with persistence tiers"
```

---

## Task 2: Collect shadows in BleService

**Files:**
- Modify: `mobile-app/lib/services/ble_service.dart`

**Interfaces:**
- Consumes: `Observation` with `kind == ObsKind.shadow` arriving from the existing TLV walk.
- Produces: `List<Observation> get shadows` — newest-first, **deduped by MAC** (a device re-alerting updates its row rather than appending), and a `ValueNotifier`-style change signal via the existing `notifyListeners()`.

- [ ] **Step 1: Add the shadow table.** Near `_alerts`, add:

```dart
  // Shadow hits deduped by device MAC — unlike the append-only alert log, a shadowing device
  // is ONE row whose score/counters climb as it re-alerts. Newest-first on read.
  final Map<String, Observation> _shadows = {};
  List<Observation> get shadows {
    final v = _shadows.values.toList();
    v.sort((a, b) => (b.shadowScore ?? 0).compareTo(a.shadowScore ?? 0));
    return List.unmodifiable(v);
  }
```

- [ ] **Step 2: Route shadow observations.** In the observation-ingest path (where `_obs[...]` is filled and alerts are appended), add before the generic handling:

```dart
    if (o.kind == ObsKind.shadow) {
      _shadows[o.macString] = o;
      ShadowAlerts.instance.onShadow(o);   // Task 4 wires this; no-op until then
      notifyListeners();
      continue; // shadows live in their own table, not the scan tables
    }
```

(Adjust `continue`/`return` to match the surrounding loop shape.)

- [ ] **Step 3: Verify the app still analyzes and builds.**

Run: `cd mobile-app && flutter analyze lib/services/ble_service.dart`
Expected: No issues (temporarily stub `ShadowAlerts` if Task 4 isn't in yet — or reorder to do Task 4 first).

- [ ] **Step 4: Commit.**

```bash
git add mobile-app/lib/services/ble_service.dart
git commit -m "feat(app): deduped shadow table in BleService"
```

---

## Task 3: The SHADOW tab

**Files:**
- Create: `mobile-app/lib/screens/shadow_screen.dart`
- Modify: `mobile-app/lib/main.dart`

**Interfaces:**
- Consumes: `bee.shadows`, `Observation.shadowHeadline/tierBadge/shadowScore/shadowWindows/shadowLocations`.
- Produces: `class ShadowScreen extends StatelessWidget`.

- [ ] **Step 1: Build the screen.** Create `shadow_screen.dart` with a `ListenableBuilder` over `bee`:
  - **Header stat row** (reuse the `_summary`-style cards): `TRACKED` (`bee.shadows.length`), `HEADLINE` (count where `shadowIsHeadline`), `PEAK` (best score).
  - **Headline list:** every shadow with `shadowIsHeadline`, sorted by score desc. Each row: `⚠ shadowHeadline`, a tier badge (`tierBadge`), a score bar (`shadowScore! / 255`), and a summary line `seen ${shadowWindows} windows · ${shadowLocations} locations · peak ${rssi} dBm`, footer `device ${macString}`. Tracker rows red, stable rows amber.
  - **Ambient section:** Tier-3 (`randomized`) rows collapsed behind a single muted expandable header `AMBIENT (RANDOMIZED) ×N` — reuse the collapse pattern from `_AlertsDashboard._categoryCard`.
  - **Empty state**, stating the honest scope verbatim:
    `'Nothing shadowing you.\n\nFlags trackers and stable-ID devices that linger across places. A modern phone that randomizes its address may not be caught.'`

- [ ] **Step 2: Add the nav item + route.** In `main.dart`'s nav `Row`, insert between RECON and CHAT:

```dart
          item('SHADOW', 3, live: connected),
```

and route index 3 to `const ShadowScreen()` in the screen switch (index 3 was vacated by STINGER — reusing it keeps CHAT/SETTINGS indices stable).

- [ ] **Step 3: Analyze.**

Run: `cd mobile-app && flutter analyze lib/screens/shadow_screen.dart lib/main.dart`
Expected: No issues found.

- [ ] **Step 4: Commit.**

```bash
git add mobile-app/lib/screens/shadow_screen.dart mobile-app/lib/main.dart
git commit -m "feat(app): SHADOW tab ranking shadowing devices by tier + persistence score"
```

---

## Task 4: Haptic + notification alerts (discreet mode)

**Files:**
- Create: `mobile-app/lib/services/shadow_alerts.dart`
- Modify: `mobile-app/pubspec.yaml`
- Modify: `mobile-app/android/app/src/main/AndroidManifest.xml`

**Interfaces:**
- Produces: `class ShadowAlerts { static final instance; Future<void> init(); void onShadow(Observation o); bool discreet; }`

- [ ] **Step 1: Add the package.** (Use `pub add` so the current compatible version is resolved rather than a guessed pin.)

Run: `cd mobile-app && flutter pub add flutter_local_notifications`
Expected: `pubspec.yaml` gains the dependency; `flutter pub get` succeeds.

- [ ] **Step 2: Write the service.** `shadow_alerts.dart`:
  - `init()` — create an Android notification channel `bee_shadow` (importance high, but **no sound** so it stays discreet by default) and request the `POST_NOTIFICATIONS` runtime permission on Android 13+.
  - `onShadow(Observation o)` — **return immediately unless `o.shadowIsHeadline`** (Tier-3 never alerts). Then de-dupe: skip if this MAC alerted within the last 5 minutes (a `Map<String, DateTime>`). Otherwise:
    - `HapticFeedback.heavyImpact()` (from `package:flutter/services.dart`), and
    - unless `discreet`, show a local notification titled `'Something is shadowing you'` with body
      `'${o.shadowHeadline} · seen at ${o.shadowLocations} locations'`.
    - When `discreet == true`: haptic only — no notification, no sound, no screen wake (so reacting doesn't tip off a tail).
  - Expose `discreet` as a settable flag (wired to a SETTINGS toggle in Task 6).

- [ ] **Step 3: Declare Android permissions.** In `AndroidManifest.xml`, above `<application>`:

```xml
    <uses-permission android:name="android.permission.POST_NOTIFICATIONS"/>
    <uses-permission android:name="android.permission.VIBRATE"/>
```

- [ ] **Step 4: Analyze + run the suite.**

Run: `cd mobile-app && flutter analyze && flutter test`
Expected: No issues; all tests pass.

- [ ] **Step 5: Commit.**

```bash
git add mobile-app/lib/services/shadow_alerts.dart mobile-app/pubspec.yaml mobile-app/pubspec.lock mobile-app/android/app/src/main/AndroidManifest.xml
git commit -m "feat(app): haptic + notification shadow alerts with discreet mode"
```

---

## Task 5: Background delivery (Android foreground service)

**Files:**
- Modify: `mobile-app/pubspec.yaml`
- Modify: `mobile-app/android/app/src/main/AndroidManifest.xml`
- Modify: `mobile-app/lib/services/shadow_alerts.dart` (start/stop hooks)

**Interfaces:**
- Produces: a foreground service that keeps the BLE link alive while the app is backgrounded, so pocketed alerts actually arrive.

- [ ] **Step 1: Add the package.**

Run: `cd mobile-app && flutter pub add flutter_foreground_task`
Expected: dependency added, `pub get` succeeds.

- [ ] **Step 2: Declare the service + permissions.** In `AndroidManifest.xml` add:

```xml
    <uses-permission android:name="android.permission.FOREGROUND_SERVICE"/>
    <uses-permission android:name="android.permission.FOREGROUND_SERVICE_CONNECTED_DEVICE"/>
```

and inside `<application>` declare the package's service with `android:foregroundServiceType="connectedDevice"` (a BLE link is a connected-device use, which is what modern Android requires for this case).

- [ ] **Step 3: Start it with the BEE connection.** Start the foreground task when a BEE connects (persistent notification text: `'BEE is watching'`), stop it on disconnect. Keep the notification copy honest and boring — it sits in the shade indefinitely.

- [ ] **Step 4: Build a release APK to prove the manifest/service config is valid.**

Run: `cd mobile-app && flutter build apk --release`
Expected: `Built build/app/outputs/flutter-apk/app-release.apk`.
(If the Kotlin cross-drive incremental bug reappears — `Could not close incremental caches` — add `kotlin.incremental=false` to `android/gradle.properties`, build, then **revert it**; it is a local workaround, not a committed setting.)

- [ ] **Step 5: Commit.**

```bash
git add mobile-app/pubspec.yaml mobile-app/pubspec.lock mobile-app/android/app/src/main/AndroidManifest.xml mobile-app/lib/services/shadow_alerts.dart
git commit -m "feat(app): foreground service so shadow alerts arrive while pocketed"
```

---

## Task 6: Discreet-mode toggle in SETTINGS

**Files:**
- Modify: `mobile-app/lib/main.dart` (SETTINGS screen)

- [ ] **Step 1: Add the toggle.** In the SETTINGS screen, add a switch row **DISCREET ALERTS** with the subtitle `'Vibration only — no sound or screen wake, so reacting to an alert does not tip off a tail.'`, persisted via the existing `shared_preferences` usage and bound to `ShadowAlerts.instance.discreet`.

- [ ] **Step 2: Analyze.**

Run: `cd mobile-app && flutter analyze lib/main.dart`
Expected: No issues found.

- [ ] **Step 3: Commit.**

```bash
git add mobile-app/lib/main.dart
git commit -m "feat(app): discreet-alerts toggle in settings"
```

---

## Task 7: On-device verification

**Files:** none (verification only).

- [ ] **Step 1: Install to the tablet.** Build and install — note `flutter install` alone can push a **stale** APK, so build first:

```bash
cd mobile-app && flutter build apk --release
adb install -r build/app/outputs/flutter-apk/app-release.apk
```

- [ ] **Step 2: Confirm the tab renders.** Open the app, connect to the BEE, open **SHADOW**. With no hits it must show the honest empty state.
- [ ] **Step 3: Confirm a real shadow arrives.** Run the firmware's persistence e2e (Plan A Task 9 — the beacon in `PERSIST_MODE` plus either two BEEs or a walk between two Wi-Fi areas). A headline row should appear with tier badge, score bar, and the window/location counts matching the firmware's serial `SHADOW` log.
- [ ] **Step 4: Confirm the alert fires.** Phone pocketed / app backgrounded → the haptic + notification arrive. Toggle **DISCREET ALERTS** → vibration only, no notification.
- [ ] **Step 5: Honesty check.** A randomized-address device must appear only in the muted **AMBIENT** section — never a headline, never a buzz.
- [ ] **Step 6: Verify via adb screenshots, not BEE serial.** Opening the BEE's serial monitor resets the S3 and drops the BLE link (see the project memory) — capture with `adb exec-out screencap` instead.

---

## Self-review notes

- **Spec coverage:** wire decode (§7) → Task 1; shadow table (§2.2) → Task 2; SHADOW tab, tier badges, ambient collapse, honest empty state (§6) → Task 3; haptics/notifications/discreet mode (§5.1) → Task 4; foreground service (§5.1) → Task 5; the discreet toggle (§5.1) → Task 6; verification (§10) → Task 7.
- **Deferred to a follow-up (not this plan):** GPS-clustered location and probe-request fingerprinting (§2.2, §11) — both need the firmware/app split settled first and neither blocks the tab shipping; RSSI tail-localization (§9) needs multi-BEE RSSI aggregation.
- **Cross-plan dependency:** Task 1's byte layout must stay identical to the shipped firmware `TLV_SHADOW` (Plan A Task 5). If protocol-guardian revises the record during the `docs/ARCHITECTURE.md` reconciliation, update both sides together.
