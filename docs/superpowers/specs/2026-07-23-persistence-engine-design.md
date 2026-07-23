# PROJECT BEE — Persistence Engine ("Shadow Detection") Design

**Date:** 2026-07-23
**Status:** Design approved; pending implementation plan
**Feature:** A device-persistence / counter-surveillance engine that flags devices lingering
with the operator across **time** and **location** — a self-contained, portable "CYT-lite"
(Chasing Your Tail) capability.

---

## 1. Purpose & honest scope

Flag devices that persist with the operator across time and place, ranked by a confidence
that is **tiered by how trustworthy each device's identifier is**. The output is a ranked
**shadow list** — *"these devices have been with you across N locations over M minutes"* —
plus a 0–1.0 persistence score per device. It is **never** a binary "you are being followed."

**Reliably detectable (the marketed capability):** dedicated trackers (AirTag / Find My /
Tile-class) and stable-identifier devices (legacy / IoT / un-randomized gear).

**Explicitly NOT claimed:** reliable detection of a determined human tail carrying a modern
smartphone. Since ~2020 (iOS 14, Android 8/10) phones randomize WiFi probe-request MACs and
rotate BLE Resolvable Private Addresses (~15 min), so a passive sniffer's view of a modern
phone is not a stable identifier. This limitation is stated in the product UI, not buried.

### Positioning context (from market research, 2026-07-23)

- **Reference:** Chasing Your Tail NG (Argelius Labs, MIT-licensed) is a DIY Linux/Kismet
  stack using WiFi **probe requests** + GPS, with four overlapping 5-minute rolling windows,
  ~100 m location clustering, and a 0–1.0 persistence score with a device whitelist.
- **BEE's edge over CYT is polish & portability**, not detection power — a pocketable,
  no-laptop, clean-UI device. The engine design leans into the standalone-hardware advantage.
- **Framing is strictly self-protective** ("is a device lingering near *me*"), never
  target-tracking ("find who is following someone") — the safer legal and reputational posture,
  matching how AirGuard / Apple Tracker Detect are positioned. Marketing copy that names a
  third party ("track your ex") is out and needs counsel before any launch claim.
- Passive receive-only reception of unencrypted probe/advertisement broadcast metadata is a
  comparatively low legal-risk category (US Wiretap Act public-access exception, *Innovatio*),
  but state stalking/eavesdropping statutes need a real lawyer before shipping claims.

---

## 2. Architecture — hybrid (BEE core + app enrichment)

The engine follows the existing **sense-on-BEE / aggregate-in-app** split.

### 2.1 BEE firmware — the standalone core (`mod/persist`)

A new module that subscribes to the observation bus and runs a coarse persistence engine
**on-device, with no phone required** — preserving the standalone-hardware differentiator.

- **Inputs:** `OBS_WIFI_STA` (client/probe-source devices), `OBS_BLE_DEV`, and the existing
  tracker anomalies from `classify_ble` (`ANOM_BLE_AIRTAG`, etc.).
- **State:** a rolling presence table in **PSRAM** (Xiao ESP32-S3 has 8 MB), LRU-evicted.
- **Coarse location:** a periodic snapshot of the currently-visible AP BSSID set (from
  `wifi_enum`) as a "location fingerprint"; a substantial change (below a Jaccard-similarity
  threshold) means the operator moved to a new location.
- **Output:** raises a headless `ANOM_SHADOW` hit when a Tier 1/2 device (see §3) persists
  across ≥2 AP-fingerprint locations, logged to microSD for standalone history.

### 2.2 App — enrichment (SHADOW tab)

When connected, the app ingests the same stream and adds richer correlation the phone is
better suited for:

- **GPS-clustered location** (operator's phone location, ~100 m clusters like CYT), when
  location permission is granted.
- **Longer history** in a local store (the phone has room), driving finer scoring.
- **Probe-request fingerprinting** is *reserved* (see §10) — v1 stays on raw identifiers.

---

## 3. Identifier-stability tiers (the confidence engine)

Every tracked device is classified by how trustworthy its identifier is for persistence. This
is cheap and hard-grounded in the address bits themselves.

| Tier | Meaning | Detection | Treatment |
|---|---|---|---|
| **1 — STABLE** | Globally-unique identifier | WiFi MAC with the locally-administered bit (`0x02` of octet 0) **clear** → real OUI; or BLE **public / random-static** address | High confidence — persistence across time+location is a genuine hit |
| **2 — TRACKER** | Known tracker hardware | Tracker payload signatures already in `classify_ble` (AirTag / Find My / Tile / etc.) | High attention — the rotating address is irrelevant because the *payload* betrays a tracker, and a tracker following you **is** the threat (AirGuard-style reliable core) |
| **3 — RANDOMIZED** | Rotating / untrustworthy ID | WiFi MAC with `0x02` **set** (locally administered); or BLE **Resolvable/Non-resolvable Private Address** with no tracker signature | Informational only — cannot be tracked reliably across rotation; surfaced quietly, **never a headline alert** |

BLE address type comes from the advertisement's address-type field / the top two bits of the
address MSB (RPA = `0b01`). WiFi randomization is the locally-administered bit.

---

## 4. Persistence model & scoring

Borrows CYT's proven shape:

- **Time-persistence:** overlapping **rolling time windows** (start with 4 × 5 min) for
  short-term persistence, plus a longer **reappearance** check (seen again after a gap —
  stronger signal than continuous presence).
- **Location-persistence:** count of **distinct vantage points** a device was seen at, unioned
  across the three location sources — AP-fingerprint sets (firmware), GPS clusters (app), and
  swarm nodes (a device seen by ≥2 mesh BEEs = ≥2 locations).
- **Score:** `f(time-persistence, location-persistence, identifier-tier)` → 0–1.0. Tier 3
  devices are capped low regardless of raw persistence (honesty guard).

---

## 5. Alert model

- A **headline shadow alert** fires only when a **Tier 1 or Tier 2** device crosses thresholds
  on **both** axes — e.g. **≥3 time windows AND ≥2 distinct locations** (thresholds tunable).
- **Tier 3** devices are never surfaced as a list — a rotating identifier can't be deduplicated
  or counted meaningfully, so an "ambient device count" would just churn and mislead. Tier 3
  exists purely to **suppress**: it's the honesty guard that keeps a randomized address from
  ever raising a headline (no crying wolf on every passing phone).
- **Standalone BEE** raises the coarse version (Tier 1/2 across ≥2 AP-fingerprints) headless
  and logs it; the **app** does the richer multi-source scoring and the full list.

### 5.1 Phone alert delivery (haptics + notifications)

The phone is the primary in-the-moment alert channel — more discreet than a device buzzer,
which matters for counter-surveillance (feel it in your pocket without visibly checking a
screen). On a headline shadow alert the app:

- fires a **local notification** ("A device has been shadowing you across 2 locations") that
  works while the app is backgrounded;
- triggers a **haptic vibration** pattern; and
- offers a **discreet mode** — vibration-only, no sound, no screen wake — so reacting to the
  alert doesn't tip off a tail.

Tier 3 (randomized) hits never notify or vibrate; only Tier 1/2 headline alerts do.

**Background operation:** delivering alerts while the phone is pocketed requires the app to
keep the BLE link alive in the background via an Android **foreground service** (a persistent
"BEE is watching" notification). Pocketed alerting is the point of the feature, so this is
part of the design — and the main added cost of this section. Alerts also work in the
foreground without the service; the service only covers the backgrounded case.

---

## 6. App UI — the `SHADOW` tab

A sixth tab alongside HIVE / SWARM / RECON / CHAT / SETTINGS (its own tab, to ease feature
testing).

- **Header stat row:** current location label (AP-fingerprint or GPS cluster), # devices
  tracked, # shadow hits.
- **Shadow list**, ranked by persistence score. Each row: device label + **tier badge**
  (STABLE / TRACKER / RANDOMIZED), a score bar, and a one-line summary
  (`seen 4 windows · 2 locations · peak −41 dBm`). Only Tier 1/2 headline devices are ever
  listed. Tier 3 (randomized) devices are **not** shown — rotating identifiers can't be
  deduplicated or counted meaningfully, so there is no honest "ambient" list to show; Tier 3
  exists only to keep those devices out of the headline list, not to display them.
- **Detail view** (tap a row): first/last seen, the distinct locations, the RSSI trail.
- **Empty state** states the honest scope: *"Flags trackers and stable devices lingering
  across places. A modern phone that randomizes its address may not be caught."*

---

## 7. Wire contract (→ protocol-guardian formalizes the bytes)

A shadow hit carries more than the current `OBS_ANOMALY` record holds. Required fields:

- device MAC (6)
- identifier tier (STABLE / TRACKER / RANDOMIZED)
- time-persistence (window count)
- location-persistence (distinct-location count)
- persistence score (0–255 quantized 0–1.0)
- first-seen / last-seen timestamps
- rssi (peak / last)

Implementation options for the record: a dedicated new `OBS_` kind + TLV, or an extended
anomaly record. **protocol-guardian owns the exact byte layout** and produces the paired
C++/Dart change list **before** firmware or app code is written — same discipline as every
other wire change. The existing `swarm` `TLV_ORIGIN` attribution is reused so a peer BEE's
shadow observations are location-attributable.

---

## 8. Storage & retention

- **Firmware:** rolling presence table in PSRAM (cap ~512–1024 devices, LRU evict); shadow
  hits appended to a microSD log for standalone history; CYT-style ~14-day local scope ceiling.
- **App:** its own longer local history store (phone has room), feeding the richer scoring.

---

## 9. Swarm interaction

The swarm turns the weakest half of the engine — location-persistence — into its strongest.
It is a first-class part of this design, not a later add-on.

- **Distributed vantage points = hard location-persistence.** Multiple BEEs at different
  physical places give simultaneous, genuinely-distinct vantage points. "Seen at 2 locations"
  stops being an inference from a moving AP-fingerprint and becomes fact: BEE-A (home) and
  BEE-B (office) both saw the device. This is the capability a single roaming CYT rig cannot
  match, and the design's real differentiator.
- **`origin ID` is a location key.** The gossip mesh already forwards peers' sightings to the
  connected BEE tagged with `TLV_ORIGIN` (the `SEEN BY BEE-xxxx` attribution). The persistence
  engine buckets a device's sightings by origin ID as an additional location dimension, unioned
  with AP-fingerprint and GPS.
- **Correlation location.** Each BEE runs its own local time + AP-fingerprint persistence and
  raises its own `ANOM_SHADOW` hits. The app unions sightings and shadow hits across all peers
  by MAC + origin. Firmware-level cross-node correlation over the mesh is also part of the
  design — a device flagged by ≥2 BEEs is escalated at the mesh level, not only in the app — so
  a phone-less swarm still raises multi-location shadow alerts.
- **RSSI localization of the tail.** Multiple BEEs' RSSI on the same device gives a rough
  triangulation / proximity estimate, surfaced as a coarse "where the shadow is" hint.
- **Roster self-suppression.** Swarm members are constantly near each other, so the engine
  inherits the existing `swarm_roster_contains()` exclusion: `ANOM_SHADOW` never fires on a
  fellow BEE.
- **Two deployment modes:**
  - *Mobile* — carry one or a few; time-persistence + AP-fingerprint + any peers in range.
  - *Stationary net* — drop several around a location (a perimeter); they collectively flag
    external devices that linger or reappear across the perimeter ("who's casing this place").

**Mesh-propagation scope:** cross-BEE correlation depends on peers' raw device sightings (not
only anomalies) reaching the correlating node over ESP-NOW, whose bandwidth is limited. The
exact propagation model — full sightings vs. summarized digests — is drawn by protocol-guardian
alongside the wire record (§7).

---

## 10. Testing

- **Tier classification (unit-level):** feed a globally-unique-OUI MAC vs. a locally-
  administered (`0x02`-set) MAC vs. a BLE RPA → assert STABLE / RANDOMIZED; feed a tracker
  payload → TRACKER.
- **Time-persistence:** a stable-ID BLE beacon left running climbs windows → fires after the
  threshold.
- **Location-persistence (single BEE):** carry the BEE + a stable-ID test device between two AP
  environments (or inject two AP-fingerprints on the bench) → a device present in both crosses
  the location threshold. Extend `tools/bee_test_beacon` with a **persistent stable-address
  mode** (fixed public address, no rotation) for this.
- **Location-persistence (swarm):** two BEEs + one stable-ID device seen by both → escalates to
  a multi-location shadow hit; a fellow BEE is never flagged (roster suppression).
- **Honesty check:** a randomizing device must **not** produce a headline alert.

---

## 11. Hard limits & framing (not scope cuts)

Honest boundaries, not deferrals:

- **5 GHz WiFi and Bluetooth Classic** device coverage is impossible on the ESP32-S3 radio — a
  genuine hardware limit of the "lite" tier, stated plainly, and the basis for a future hardware
  revision.
- **Randomized identifiers** cannot be reliably tracked across rotation (physics, not effort);
  Tier 3 stays informational. Probe-request fingerprinting (info-element / timing signatures) is
  included as Tier-3 enrichment to squeeze more signal from randomized devices, understood to be
  best-effort.
- **Framing stays self-protective** — "is a device lingering near *me*", never third-party
  targeting ("find who is following someone"). A product-identity and legal posture, affirmed,
  not a feasibility cut.

---

## 12. Design decisions to resolve during implementation

- Exact scoring formula weights and alert thresholds (tune against the soak-test noise floor).
- AP-fingerprint Jaccard-similarity threshold for "new location."
- Whether the app's longer history uses the existing local storage or a new store.
- Whitelist / "my own devices" suppression (CYT has one) to avoid flagging the operator's own
  phone/watch — important now that headline hits vibrate/notify.
- Foreground-service details: persistent-notification copy, battery impact, and how
  notification/exact-alarm permissions are requested on modern Android (§5.1).
- Firmware-vs-app split of the cross-node mesh correlation, drawn with protocol-guardian
  (§7, §9).
