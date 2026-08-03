# BEE connection claim + naming — design

- **Date:** 2026-08-03
- **Status:** Approved (design), pending implementation plan
- **Scope:** `firmware-idf` (+ shared `firmware/src`), the wire protocol (gossip TLV +
  BLE command ops), and the `mobile-app` Flutter client.
- **Owner call on record:** Approach **A** (BLE passkey pairing, code = 6-digit PIN);
  fun name assigned *after* bond from an **app-side** wordlist; name propagated
  **swarm-wide** in v1; unbond via **app button + microSD recovery fallback**.

## Motivation

Today any phone can connect to a BEE, and there is no way to tell which BEE is
yours beyond the MAC-derived `BEE-XXXXXX` name. The BLE link is encrypted
(LE Secure Connections + bonding) but pairing is **Just Works** (`NO_INPUT_OUTPUT`),
so there is no code, no ownership, and no barrier to a stranger bonding and
controlling the device.

This adds a claim model: a BEE ships **UNCLAIMED** with a 6-digit code in its
advertised name; the first phone to pair with that code becomes its exclusive
**owner**; the BEE then takes a friendly, human-recognizable name that the whole
swarm sees, and refuses control from anyone else until released.

## Threat model (explicit)

- **Real teeth = bond exclusivity / trust-on-first-use.** Once a BEE is claimed,
  it disconnects any non-owner central. First-to-claim wins.
- **The code is NOT a strong secret.** It is broadcast in the plaintext advertised
  name (`BEE-482913`), so a passive attacker can read it and could pre-claim a BEE
  *before* the owner does. Mitigation is operational: claim your BEEs immediately
  on setup. This is accepted for the DEFCON build.
- **Out of scope (future):** moving the secret off the air (printed sticker / QR)
  to make the passkey a true MITM secret; a stronger challenge-response. The
  design leaves room for this (the code source is the only thing that changes).

## States

A BEE is in exactly one of two persisted states.

### UNCLAIMED (factory / after release)
- Owns a 6-digit `code` (see below); advertises GAP name `BEE-<code>`.
- Pairing is **MITM passkey**, `DISPLAY_ONLY`: the BEE injects `code` as the
  passkey the central must enter.
- Any central may connect and **read** scan data. Any **control** (WRITE_ENC)
  triggers pairing → the OS PIN prompt → entering `code` completes the bond.
- First successful pairing → transition to CLAIMED (latch owner).

### CLAIMED (bonded to one phone)
- Stores `owner` (peer identity address), `claimed = true`, and `name`.
- Advertises GAP name = `name` (e.g. `Buzzby`).
- **Exclusivity (enforced at encryption, not at connect):** all reads are `READ_ENC` and all
  control writes are `WRITE_ENC`, so an unencrypted (= unbonded, = non-owner) central can neither
  read scan data nor control the BEE. On pairing completion (`ENC_CHANGE`) the resolved peer
  identity is checked: a non-owner is disconnected and its bond deleted; the owner proceeds.
  *Note:* exclusivity is deliberately NOT enforced by dropping the connection at GAP-connect —
  an unbonded central is indistinguishable from a stranger there, so a connect-time drop would
  also lock the legitimate owner out of re-pairing after a bond loss (reinstall/OS reset). The
  residual is that a non-owner may open (but do nothing with) the connection until it tries to
  pair.
- Stays until the owner renames it (`SetName`) or releases it (`Release` / SD).

## The code

- 6 random digits, zero-padded (`000000`–`999999`), generated **once on first
  boot** and persisted in NVS. Never regenerated except on a factory wipe.
- It is the BLE passkey (numeric, 6 digits — exactly the BLE passkey shape).
- Displayed to humans only via the advertised name while UNCLAIMED.

## The name

- **Wordlist lives in the app.** ~60–100 BEE-themed names (e.g. `Buzzby`,
  `Stinger`, `Dronefang`, `Waxwing`, `Combsworth`, `Queenie`). The app picks a
  random name **not already used by a BEE it knows** (its bonded/roster set) to
  avoid collisions within one operator's fleet.
- On a successful *first* bond, the app auto-assigns a name and writes it to the
  BEE via `SetName`. The BEE persists it (NVS), sets its GAP name, and broadcasts
  it to the swarm.
- **Rename later** is the same `SetName` path — it now writes to the BEE
  (persisted + swarm-propagated), superseding the old app-local `nicknameFor`
  nickname. `nicknameFor` may remain only as a local display fallback for a BEE
  the app has not yet learned a hardware name for.
- Bounded to **≤20 UTF-8 bytes** (keeps the adv name and gossip record bounded).

## Firmware (`firmware-idf` + shared `firmware/src`)

1. **Pairing switch** (`ble_host.cpp`): `sm_io_cap = DISPLAY_ONLY`, `sm_mitm = 1`,
   keep `sm_sc = 1`, `sm_bonding = 1`. On `BLE_GAP_EVENT_PASSKEY_ACTION` with
   action `BLE_SM_IOACT_DISP`, inject the stored `code` via `ble_sm_inject_io`.
   Just-Works is removed.
2. **Code lifecycle**: generate-once + persist in NVS; expose to the advertising
   name builder so UNCLAIMED advertises `BEE-<code>`.
3. **Claim latch**: on pairing-complete (`ENC_CHANGE` success) while UNCLAIMED,
   record the peer identity address as `owner`, set `claimed`, persist (NVS + SD
   mirror). While CLAIMED, on `BLE_GAP_EVENT_CONNECT`, if the peer ≠ `owner`,
   `ble_gap_terminate` immediately.
4. **`SetName`** command op (owner-only, WRITE_ENC): validate length ≤20, persist
   name (NVS), `ble_svc_gap_device_name_set`, restart advertising, and mark the
   name dirty for the swarm broadcaster. Used for both initial assignment and
   rename.
5. **`Release`** command op (owner-only, WRITE_ENC): delete the BLE bond
   (`ble_store_util_delete_peer`), clear `owner`/`claimed`/`name` (NVS + SD),
   revert to UNCLAIMED, re-advertise `BEE-<code>`.
6. **Swarm name propagation**: emit `TLV_NAME` on change and on a slow periodic
   cadence (piggybacking the existing gossip beacon path); store received names
   in `swarm_roster` keyed by `node_id`.

### Persistence & microSD recovery
- `code`, `owner`, `claimed`, `name` persist in NVS (authoritative).
- Claim state is **mirrored to microSD** (e.g. `/claim.bin`).
- **Lost-phone recovery**: at boot, if `/RELEASE` exists on the card (or the claim
  file is absent/removed), force UNCLAIMED (clear bond + owner + name), delete the
  `/RELEASE` marker, and re-advertise `BEE-<code>`. So: pull card → drop `RELEASE`
  → reinsert → power-cycle → reclaim. The SD marker is trusted **only** as a local
  physical-access gesture; it is never accepted over the air.

## Wire protocol (protocol-guardian owns; defined before firmware/app implement)

- **`TLV_NAME { node_id: u16, name_len: u8, name[name_len] }`** — new gossip
  record. Relayed like other gossip; peers upsert `swarm_roster[node_id].name`.
  Documented in `docs/ARCHITECTURE.md` §4 (gossip) + the TLV vocabulary, and
  `docs/PROTOCOL.md`.
- **Two new command ops** on the existing Command characteristic (`BEE00101`,
  WRITE_ENC): `CMD_SET_NAME { len:u8, utf8[len] }` and `CMD_RELEASE {}`. No new
  GATT characteristic.
- Both firmware serializer (C++) and app deserializer (Dart) updated together;
  audited for agreement.

## App (`mobile-app`)

- **Scan list**: UNCLAIMED BEEs render as `BEE-<code>`; CLAIMED render their name
  (`Buzzby`). The scan filter continues to match on the Control UUID, so a
  non-`BEE`-prefixed name still resolves. Add a small claimed/lock affordance.
- **Claim/connect flow**: tap → connect → request bond (a WRITE_ENC access or an
  explicit `createBond`) → **OS PIN dialog** → user types `code` → on bond
  success, the app picks an unused wordlist name and writes `SetName`. The BEE
  becomes `Buzzby`. If a phone connects to a BEE already claimed by another
  device, it is disconnected → show "Claimed by another device — release it there
  or use the SD recovery."
- **Rename UI**: writes `SetName` to the BEE (persisted + propagated) instead of
  only setting a local nickname.
- **Release button** (BEE detail/settings): writes `Release`, then removes the OS
  bond (`removeBond`) and forgets the device locally.
- **SWARM view**: display peer names from the roster (`TLV_NAME`).
- **Wordlist module**: pure Dart, injectable RNG, dedups against known names —
  unit-testable.

## Error handling

- **Wrong code** → OS pairing fails → app surfaces "Pairing failed — check the
  code shown in the BEE's name (`BEE-XXXXXX`)."
- **Claimed by another** → immediate disconnect → explanatory message (above).
- **`SetName`/`Release` from a non-owner** → firmware rejects (not permitted); app
  should never reach this (control is gated on the owner bond).
- **Stale bond** (BEE released elsewhere, phone still thinks it's bonded) →
  reconnect/repeat-pairing path clears the stale bond and re-pairs (reuses the
  existing repeat-pairing handling).
- **Release while disconnected** → not possible over the air by design → user
  uses the SD `/RELEASE` fallback.
- **Name collision within a fleet** → app re-rolls the wordlist pick.

## Testing

- **Firmware (host tests where logic is pure):** code generation/format, the
  claim state machine (unclaimed→claimed→released), name persistence encode.
- **Protocol host test:** `TLV_NAME` encode/decode round-trip; serializer/
  deserializer agreement.
- **App unit tests:** wordlist picker (random with injected RNG, no collision),
  claim/name state → scan-row mapping.
- **App widget test:** scan list renders claimed (`Buzzby`) vs unclaimed
  (`BEE-<code>`) rows correctly.
- **On-device manual matrix:** pair with code → name assigned + advertised;
  second phone rejected; rename propagates to a second BEE's SWARM view; release
  reverts to `BEE-<code>`; SD `/RELEASE` reclaim after a "lost" phone.
- **Security review** (security-reviewer) before merge: owner enforcement can't be
  bypassed, WRITE_ENC gating intact, `SetName`/`Release` replay considerations, SD
  marker never honored over the air, no reintroduced transmit capability.

## Suggested implementation sequencing (for the plan)

Everything below is v1 scope; this is ordering, not cut lines.

1. **Protocol first** (protocol-guardian): define `TLV_NAME`, `CMD_SET_NAME`,
   `CMD_RELEASE`; update ARCHITECTURE/PROTOCOL docs.
2. **Link auth + claim + naming on the BLE link** (firmware + app): passkey
   pairing, code, claim latch, owner exclusivity, `SetName`/`Release`, app claim
   flow + rename + release + wordlist. This is the self-contained core and can be
   demoed without the swarm piece.
3. **Swarm name propagation** (firmware + app): `TLV_NAME` emit/store + SWARM view
   display. Largest new surface and the main schedule risk; sequenced last so a
   slip here doesn't block the core claim UX.

## Out of scope / possible follow-ups

- Moving the code off the air (sticker/QR) for true passkey secrecy.
- Stronger challenge-response or rotating codes.
- Multi-owner / delegated access.
- Transferring a claim between phones without a full release + re-claim.

## Accepted residuals (DEFCON build)

- **NOTIFY streams are not encryption-gated for subscription.** The value READs on
  config/status/telemetry/identity are `READ_ENC` (fail-closed for non-owners), but NimBLE's
  `READ_ENC` flag does not cover notifications, and the auto-created CCCD does not require
  encryption to subscribe. So `scanstream` (scan data) and `msgstream`/`msgstatus` (message
  text/status) rely for non-owner exclusivity on the connect-time unbonded-drop
  (`ble_bridge_idf.cpp`: terminate any unbonded central while CLAIMED). That drop fires in the
  GAP CONNECT event, before a central can complete a CCCD subscribe (which needs a post-connect
  ATT write), so in practice a non-owner is dropped before any notification can flow. Accepted for
  DEFCON as the same async-race class the READ_ENC change closed for reads; **verify on hardware**
  that the connect drop wins the race. Full fix (future): gate CCCD subscription behind encryption
  (secured CCCD / min-key-size) for parity with reads.
