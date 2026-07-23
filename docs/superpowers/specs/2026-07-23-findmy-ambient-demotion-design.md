# Find My / AirTag — Ambient Demotion

**Date:** 2026-07-23
**Status:** Design, pending implementation
**Supersedes intent of:** the un-built "dwell-gated FIND MY TRACKER alert" direction

## Problem

The `FIND MY TRACKER` alert fires the instant BEE sees an Apple offline-finding
beacon (`ble_scan_idf.cpp` — mfg `0x004C`, type `0x12`). In practice it flags
constantly on the operator's own gear (a MacBook, iPhone, AirPods, or AirTag all
emit type `0x12` in "separated" mode), and it lands in the same threat stream as
real, actionable hits.

Three facts make this alert the wrong shape:

1. **Type `0x12` is "a Find My findable device," not "an AirTag."** Passive BLE
   cannot tell the operator's own laptop from a stalker's tag — both rotate their
   address every ~15 min and move with the operator. The only durable
   discriminator (cryptographic ownership) is one Apple holds and BEE cannot.
2. **Presence detection is commodity.** Every phone, EFF's guidance, and dozens
   of apps already do "an AirTag is near you." It is table stakes, not a BEE
   differentiator — and BEE competes badly with the phone already in the
   operator's pocket.
3. **The reference tool doesn't even attempt it.** Chasing-Your-Tail / CYT-NG —
   the project BEE's persistence engine is a "cyt-lite" of — is a stable-MAC
   Wi-Fi persistence tool. It deliberately does not track Find My or address
   identifier rotation. Reaching past it into rotating-tag correlation is a trap:
   weak claims on a problem the honest reference tools decline.

## Decision

**Keep detecting Find My; stop treating it as a threat.** Demote it to a quiet,
approximate ambient readout, and remove it from the persistence engine entirely
(it can't honestly be persistence-tracked anyway). BEE's differentiated,
honest counter-surveillance value stays where the claims hold: stable-identifier
persistence (the SHADOW engine) and the swarm.

This is a demotion, not a removal — detection stays, the alarm goes.

## Scope

### Firmware
- **`ble_scan_idf.cpp`** — unchanged. `ANOM_BLE_AIRTAG` detection stays; BEE
  still emits the observation when it sees a Find My beacon.
- **`persist.cpp`** — `anom_is_ble_device()` currently accepts
  `ANOM_BLE_AIRTAG .. ANOM_BLE_FLOCK`. Narrow it to start at `ANOM_BLE_FLIPPER`
  so Find My beacons are never entered into the persistence table, never
  classified as a tracker tier, and never escalate to `OBS_SHADOW`. Update the
  block comment (lines ~64-68) — the "rotating address is irrelevant" note no
  longer applies to AirTag; only Flipper/skimmer/Flock (effectively stable/fixed)
  remain persistence-eligible.
- **`evt.h`** — update the `ANOM_BLE_AIRTAG` comment to state it is
  detection-only / ambient (not persistence-tracked). The enum value (`5`) and
  wire vocabulary are **unchanged** — no renumbering, no reserved slot.

### App
- **`ble_service.dart`** — the anomaly route (~line 531) stops logging
  `bleAirtag` into the `_alerts` threat stream. Instead, Find My sightings feed a
  small TTL-keyed presence map (`Map<String macString, DateTime lastSeen>`), and
  a `findMyNearby` getter returns the count seen within a short TTL (2 min).
  Reaping happens on read (mirrors the peer-reaper pattern). The map is cleared
  in the same place `_alerts` is cleared.
- **`observation.dart`** — `AnomSubtype.bleAirtag` stays decodable. Reframe its
  copy from threat to ambient:
  - `anomHeadline`: `FIND MY TRACKER` → `FIND MY DEVICE`.
  - `anomBadge`: `ble tracker` → `nearby`.
  - `anomIsBle` / `anomIsHot`: `bleAirtag` no longer participates in threat
    styling (it is no longer routed to the dashboard, so these are defensive —
    keep `bleAirtag` out of the "hot" set and, since it isn't a dashboard threat
    anymore, its inclusion in `anomIsBle` is moot; leave `anomIsBle` as-is only
    if some non-dashboard consumer needs it, otherwise drop `bleAirtag` from it).
    Implementer: verify no consumer breaks either way.
- **UI (`main.dart`)** — add a quiet passive line to the **alerts dashboard
  header**: `Find My nearby: N` (0 renders as a muted "Find My nearby: none" or
  hides — implementer's call, keep it low-key). It is visually distinct from the
  threat list (no severity tint, no card). Label it approximate — a footnote or
  subtitle noting the count is a rough indicator because Find My addresses
  rotate. Remove the `bleAirtag` branch from the threat `_alertCard` path (it no
  longer reaches there).

### Tests
- **`protocol_test.dart`** — a `bleAirtag` observation decodes with the new
  ambient copy; assert it is **not** added to `_alerts` and **is** counted by
  `findMyNearby`; assert TTL expiry drops it from the count.
- **Widget / `main_test.dart`** — the dashboard renders the `Find My nearby: N`
  readout and does not render a Find My threat card.
- **Firmware host tests** — if `test_persist.cpp` covers `anom_is_ble_device`
  range behavior, add/adjust a case asserting an `ANOM_BLE_AIRTAG` observation is
  ignored by persist while `ANOM_BLE_FLIPPER` is still tracked.

### Docs
- **`ARCHITECTURE.md` / `PROTOCOL.md`** — note `ANOM_BLE_AIRTAG` is
  detection-only/ambient, excluded from the persistence engine; wire value
  unchanged.
- **READMEs** (root, firmware, mobile-app) — adjust any "Find My tracker
  detection / alert" feature language to "Find My presence (ambient)".
- **`SIG_AIRTAG`** beacon mode in `tools/bee_test_beacon` — unchanged; still
  valid for exercising detection. Note in its README that it exercises ambient
  detection, not a threat alert.

## Non-goals (explicitly cut)

- No cross-rotation / class-keyed dwell for Find My. (The "beyond CYT" heuristic
  — abandoned as weak-claim scope on an unsolvable-by-passive-BLE problem.)
- No baseline/home suppression, no stable-MAC allowlist, no mark-baseline
  command. (Those existed to make a *loud* Find My alert honest; with the alert
  gone they have nothing to gate. If a stable-ID allowlist is wanted later it is
  its own feature.)
- No changes to Flipper / skimmer / Flock handling — they remain immediate
  threat alerts and persistence-eligible.

## Honesty statement (for UI/docs copy)

BEE detects Apple Find My devices nearby and shows an approximate count. It does
**not** claim to identify a specific tracker, tell the operator's own devices
from a stranger's, or determine that any device is following the operator — that
is not possible from passive BLE, and BEE does not pretend otherwise.
