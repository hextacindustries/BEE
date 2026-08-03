# Queen ambient mood — design

- **Date:** 2026-08-03
- **Status:** Approved (design), pending implementation plan
- **Scope:** `mobile-app` only (Flutter). No firmware changes.
- **Supersedes (partly):** the mood→pose mapping added for the pose art
  (`_queenPose`) and the vpet stat/pet-bond surface on the HIVE screen.

## Motivation

Now that the Queen has real expressive poses, the "virtual pet" framing —
FORAGE / ALERTNESS / BOND / RESONANCE stat meters and a pet-to-raise-Bond
care loop — no longer fits. The owner wants her to read as an **ambient,
autonomous character** whose face reflects what the BEE is sensing, not a
Tamagotchi you farm.

There is also a concrete bug: her pose is currently driven by the firmware
mood, which classifies constant scanning as `curious`. We map `curious →
thinking`, so while the BEE forages (effectively always) she is **stuck on the
thinking pose**. Decoupling from the firmware mood fixes this.

## Goals

- Her pose is chosen **app-side** from connection state, petting, and network
  events — not from the firmware vpet mood/stats.
- She is **neutral at rest** and only leaves neutral for a clear, nameable
  reason. No stuck states.
- All five pose files are used, 1:1, each with a cause the owner can point at.
- Petting stays as the one interaction: it makes her happy, and over-petting
  makes her angry.

## Non-goals

- No firmware changes. The firmware may keep sending vpet mood/stats; the app
  simply ignores them for the Queen's expression.
- SWARM / RECON / CHAT / Settings are untouched this pass. Peer nodes keep their
  firmware-mood tint (they represent *other* BEEs, not the Queen).
- No persistence of any new state; mood is derived live each build.

## The model

### Pose priority (first match wins, top-down)

Evaluated on every `bee` notification inside `_HiveScreenState`:

1. **Not connected** (`bee.link != connected`) → `sleepy`
2. **Sulking** (over-pet cooldown active) → `angry`
3. **Recently petted** (happy window active) → `happy`
4. **Active threat** (recent `anomaly` observation) → `thinking` — *held* while
   the threat stays live
5. **Recent discovery** (a new network/device just appeared) → `thinking` —
   brief blip
6. **Otherwise** → `neutral`

Interaction states (2, 3) sit above ambient states (4, 5) so a pet briefly
overrides her resting face; when the window elapses she reverts to ambient
(thinking if a threat is still live or something just appeared, else neutral).
`sleepy` outranks everything because there is no BEE to react to.

### Petting

- Petting is enabled **only while connected** (she sleeps with no BEE linked).
- Each tap → `happy` for `kHappyHold` (~4 s), refreshed by continued taps.
- More than `kPetBurstCount` taps (~5) within `kPetBurstWindow` (~5 s) → `angry`
  for `kAngryHold` (~5 s).
- While `angry`, taps do not register (she is sulking) until the cooldown ends,
  then she returns to neutral.
- All four values are named constants at the top of the file so the feel can be
  retuned by testing on-device.

The existing pet side effect (`bee.petBee()` raising Bond server-side) is
**removed from the interaction** — petting is now purely expressive. (Confirm
during planning whether `petBee()` should still be called for any non-Bond
reason; default is to stop calling it.)

## Signal derivation (all from existing app data)

`_HiveScreenState` already rebuilds via `ListenableBuilder(listenable: bee)`.
It keeps a small amount of local tracking:

- **Active threat** — the app receives `ObsKind.anomaly` observations
  (`bee.observations`). Maintain `_lastAnomalyAt`, refreshed whenever the set of
  anomaly observations grows or updates. `threatActive == now - _lastAnomalyAt <
  kThreatHold`. Because anomalies are discrete flood-window events (not a
  constant like foraging), holding for `kThreatHold` (~a few s past the last
  anomaly) reads as "held while live" without re-creating a stuck state.
- **New discovery** — `bee.observations` come from a map keyed `"kind:mac"`.
  Track the known key set in `_knownObsKeys`. When new keys appear (and it is
  not the first populated build), set `_discoveryUntil = now + kDiscoveryBlip`.
  Diffing the key set means a steady stream of updates to *known* devices does
  not re-trigger — only genuinely new devices/APs do.

Both timers decay naturally; no polling needed beyond the existing
notification-driven rebuilds plus the animation ticker already running.

## UI changes (HIVE screen)

- **Remove** the 4-across stat row (FORAGE / ALERTNESS / BOND / RESONANCE) and
  the `_statCell` helper.
- **Remove** the big colored MOOD word and the stat-driven "why" line.
- **Add** one short lowercase caption under the Queen reflecting her state:
  - sleepy → `sleeping`
  - neutral → `all quiet`
  - happy → `you're spoiling me ♥`
  - angry → `hey — quit it`
  - thinking (threat) → `threat on the network`
  - thinking (discovery) → `new network spotted`
- **Queen hero** keeps the bob + halo + tap-to-pet. Pose comes from the priority
  model above (replacing the `_queenPose(mood, …)` call).
- **Happy heart** flourish stays on a successful pet. **No** separate anger mark
  — the vein/vexed mark is already part of the angry art.
- **Halo tint** follows her state instead of the firmware mood color:
  happy = warm, angry = red, thinking = amber, neutral = accent, sleepy = slate.

## Kept as-is

- Linked-BEE node ("tap · scans + control") and the peer-node row — functional
  mesh UI, not the gamey part. Peer nodes keep their firmware-mood tint.
- Connected label + tap-to-rename.
- The theme system (palettes / softness / backdrop) from the prior pass.
- The disconnected view's BEE picker.

## Constants (initial, tunable)

| Constant | Meaning | Initial |
|---|---|---|
| `kHappyHold` | how long a pet keeps her happy | ~4 s |
| `kPetBurstCount` | taps within the window that trip anger | ~5 |
| `kPetBurstWindow` | window for counting the burst | ~5 s |
| `kAngryHold` | how long she sulks | ~5 s |
| `kThreatHold` | hold thinking past the last anomaly | ~a few s |
| `kDiscoveryBlip` | thinking blip on a new device/AP | ~a few s |

## Out of scope / possible follow-ups

- Rolling the new visual language into SWARM / RECON.
- Tablet-optimized sizing (phone-fixed sizes render small on large screens).
- Whether the firmware should stop computing/sending vpet stats at all.
- Retiring `_queenPose`'s firmware-mood mapping app-wide if nothing else uses it.
