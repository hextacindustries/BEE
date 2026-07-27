# CYT / Shadow-Detection Rollback for DEFCON Launch — Design

**Date:** 2026-07-27
**Status:** Design approved; pending implementation plan
**Feature:** Hide the persistence / "Shadow Detection" (CYT-lite) engine — and the ambient
Find My readout that was split out of it — from the DEFCON launch build, behind a single
feature flag per side (app + firmware). Code stays in the tree; re-enabling later is a
one-line change on each side.

---

## 1. Goal & scope

For the DEFCON launch we want a clean, honest build whose feature set is exactly what we're
confident presenting. The persistence engine ("Shadow Detection" / CYT-lite) and the ambient
Find My readout are being pulled from that build — **not deleted**. The intent is to re-add
them to the UI later, so this is a *hide behind a flag*, not an excision.

**In scope (hidden for DEFCON):**

- The app's SHADOW tab (bottom-nav item + route).
- The ambient **Find My nearby** readout on the THREAT ALERTS dashboard.
- Shadow **alert delivery** — the `ShadowAlerts.onShadow` haptic/notification path and the
  DISCREET ALERTS settings toggle that gates it.
- The firmware persistence module `mod/persist` (no `OBS_SHADOW` ever emitted).

**Explicitly out of scope (stays live):**

- The **foreground service** that keeps the BLE link alive while the app is backgrounded.
  It was originally built for shadow-alert background delivery, but it is generically useful
  (other notifications could use it later) and is decoupled from CYT here. Its notification
  channel (`bee_link_service`) and copy ("Keeps the BLE link alive…") make no mention of
  shadows, so no copy change is required.

**Not touched at all (dormant code, kept compiling):**

- The entire `firmware/src/mod/persist/` tree, its TLV wire records, and its host tests.
- `mobile-app/lib/screens/shadow_screen.dart`.
- The shadow-specific half of `ShadowAlerts` (`onShadow`, notification channel, discreet
  logic) and all shadow-related Dart tests.

**Note — NOT part of this rollback:** the deauth / HID / USBee removal happens to share
commit `dbe8bd6` in history, but it is unrelated to CYT — it was stripped under time
pressure to unblock progress, not as a principled decision, and this spec neither restores
nor re-removes it. It stays as-is for now. (Flagged only for the mechanical trap: a naive
`git revert` of the CYT commits would also resurrect that code — so roll back CYT by the
flag mechanism above, not by reverting `dbe8bd6`.)

---

## 2. Approach

A single, clearly-named compile-time flag on each side, chosen over a runtime settings
toggle (we want the feature *gone* for DEFCON, not user-toggleable) and over ripping out the
wiring (which would leave half-states and break tests).

### 2.1 App — `kShadowEnabled`

New file `mobile-app/lib/feature_flags.dart`:

```dart
/// Master switch for the persistence / "Shadow Detection" (CYT-lite) feature and the
/// ambient Find My readout. Off for the DEFCON launch build; flip to true to restore the
/// SHADOW tab, Find My readout, and shadow alert delivery. See
/// docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md.
const bool kShadowEnabled = false;
```

Every user-facing CYT hook is gated on `kShadowEnabled`. With it `false`:

| Hook | File / anchor | Behavior when off |
|------|---------------|-------------------|
| SHADOW bottom-nav item | `main.dart` `_BottomNav` (~:503) | item not rendered |
| SHADOW route (tab 3) | `main.dart` body `switch` (~:396) | route not reachable (guard/omit) |
| Find My readout | `main.dart` `_findMyLine` calls (~:1247, :1284) | line not rendered |
| DISCREET ALERTS settings row | `main.dart` settings card (~:2845) | row not rendered |
| `ShadowAlerts.instance.init()` | `main.dart` (~:48) | not called (shadow channel/perms never set up) |
| `ShadowAlerts.onShadow` dispatch | `ble_service.dart` (~:559) | not called |
| Find My tracking | `ble_service.dart` `_findMy`, `findMyNearby` (~:179–190, :572) | not populated |

The bottom nav keeps its existing fixed index scheme (0 HIVE, 1 SWARM, 2 RECON, 3 SHADOW,
4 CHAT, 5 SETTINGS). Index 3 simply becomes unreachable while the flag is off — no
renumbering, so re-enabling is a pure flag flip with no positional churn.

### 2.2 Firmware — registry de-registration

In `firmware/src/core/registry.cpp`, comment out the two `mod_persist` references (the
`extern` declaration ~:20 and the `s_modules[]` entry ~:32), with a comment pointing at this
spec. The module is never inited/started, so no `OBS_SHADOW` is produced and nothing reaches
the app even if the app flag were on. The `mod/persist/` source stays in the tree and in the
build's file list; only its registration is removed.

---

## 3. The ShadowAlerts split

`ShadowAlerts` contains two independent responsibilities that this design separates:

- **Foreground service (stays live):** `startBackgroundService`, `stopBackgroundService`,
  `_ensureForegroundTaskInitialized`, `_beeLinkServiceStart`, `_BeeLinkTaskHandler`. Uses its
  own channel `bee_link_service`. Called unconditionally from `BleService` on connect /
  disconnect — unchanged.
- **Shadow alerting (gated off):** `onShadow`, `discreet`, `showNotification` /
  `_defaultShowNotification`, the `bee_shadow` notification channel, `haptic`, `_lastAlerted`.
  Reached only via the now-gated `onShadow` dispatch and the now-gated `init()`.

Because the caller (`ble_service.dart`) stops invoking `onShadow` and `main.dart` stops
invoking `init()`, the shadow half is simply never exercised when the flag is off — the class
itself needs no structural change. `ShadowAlerts.instance` is still constructed (the
foreground-service methods live on it), which is harmless: construction only sets a default
`showNotification` field.

---

## 4. Testing

- **Firmware:** existing host tests under `firmware/test/host/` (`test_persist.cpp`) compile
  and pass unchanged — they test `mod/persist` internals directly, independent of
  registration. No new firmware tests.
- **App:** existing shadow tests (`shadow_alerts_test.dart`, the shadow parts of
  `ble_service_test.dart` / `main_test.dart` / `protocol_test.dart`) still compile and pass —
  they call the gated code paths directly, not through the UI, so the flag doesn't disable
  them. Add focused coverage asserting the *flag-off* contract:
  - SHADOW nav item absent from `_BottomNav` when `kShadowEnabled == false`.
  - Find My readout absent from the THREAT ALERTS dashboard when off.
  - DISCREET ALERTS row absent from settings when off.
  - Foreground-service start/stop still fires on connect/disconnect regardless of the flag
    (guards the "stays live" contract).
- **Manual smoke (adb screenshots, per project constraint — never the pio serial monitor,
  which resets the S3):** confirm nav shows HIVE/SWARM/RECON/CHAT/SETTINGS with no SHADOW,
  THREAT ALERTS shows no Find My line, settings shows no DISCREET ALERTS row, and the
  background-link notification still appears on connect.

---

## 5. Re-enabling later

1. App: set `kShadowEnabled = true` in `feature_flags.dart`.
2. Firmware: uncomment the two `mod_persist` lines in `registry.cpp`.

No other change. This is the whole point of the flag-based approach over deletion.

---

## 6. Docs

- Update `mobile-app/README.md` and `firmware/README.md` feature checkboxes to reflect that
  Shadow Detection / persistence is present-but-disabled for the launch build (not shipped in
  the DEFCON feature set), with a pointer to this spec. (Reconcile via docs-sync after code
  lands.)

---

## 7. Open questions

None. Scope, mechanism, and the foreground-service decision are settled:

- Rollback style: **hide behind a flag** (code stays), not delete. (Decided.)
- Find My ambient readout: **included** in the hide. (Decided.)
- Flag mechanism: **single compile-time const per side.** (Decided.)
- Foreground service: **kept live, decoupled from CYT.** (Decided.)
