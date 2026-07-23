# PROJECT BEE — Queen App UI Cleanup

*Design spec · 2026-07-23 · scope: `mobile-app/lib/main.dart` (+ minor `ble_service.dart`)*

## Goal

Sort every control onto the tab where it conceptually belongs, kill dead/confusing
readouts, and fix three real bugs. After this pass:

- **SETTINGS** = app/device *meta* only (connection, app prefs, about + diagnostics, danger zone).
- **RECON** (renamed from NETWORK) = all of the BEE's live recon: scan controls + sensors + findings.
- **SWARM** = mesh peers + the BEE's beacon cadence.
- **HIVE** = the Queen as the visual centerpiece, stats anchored below her.

Firmware and the wire contract are **unchanged** — this is app-side presentation and
placement only. No new GATT chars, TLVs, or config keys.

## Out of scope (explicitly deferred)

- HIVE Queen **background art** and **wandering-vpet** animation — near-future, untouched here.
- STINGER tab **rename** — no better name than STINGER yet; keep it.
- SWARM tab visual rework beyond hosting the Beacon Cadence control.

---

## HIVE (`_HiveScreen`, `_connectedColumn` ~main.dart:657)

### Subtitle reword
`QUEEN + N IN SWARM` reads as "N total" when it means *your linked BEE + N mesh peers*.
- With peers: `LINKED BEE · N PEER(S)`
- No peers: `LINKED BEE · SOLO`

### Stats layout — "Queen-first" (option B)
Reorder `_connectedColumn` so the Queen scene is the top focal point and the four stats
sit at the **base** as a 2×2 mini-bar grid:

```
HIVE · LINKED BEE · 1 PEER
      ( Queen + peers — Expanded, top )
          MOOD · why…
 ┌ FORAGE 42 ▓▓▓ ┐  ┌ ALERT 88 ▓▓▓▓ ┐
 └ BOND   30 ▓░░ ┘  └ RESON 55 ▓▓░░ ┘
      tap the Queen to pet her
```

- Each stat cell: label + value + a thin color-coded meter bar (Forage `_green`,
  Alertness `_amber`, Bond `_orange`, Resonance `_blue`), value 0–100 → bar fill.
- Replaces the current top `Row` of bare `_statCell` numbers.
- Mood label + "why" stay directly under the Queen scene; pet hint stays at the very bottom.
- `_disconnectedColumn` unchanged (Queen + picker).

---

## RECON — renamed from NETWORK (`_NetworkScreen` ~main.dart:1451)

### Rename
`NETWORK` → `RECON` in: the bottom-nav label (`_BottomNav` item, main.dart:487), the screen
header title, and the header subtitle → `THIS BEE // SCANS + SENSORS`. Class/file can keep
their names or rename to `_ReconScreen`; user-facing strings are what matter.

### Telemetry strip (`_TelemetryCard` ~main.dart:1770)
Currently: `uptime · heap · drops · radio ch · crc err`.
- **Delete** `drops` (`busDrops`) and `crc err` (`chunkCrcErrors`) — always-zero dead metrics.
- **Move** `uptime` + `heap` out of RECON to SETTINGS → About & Diagnostics (see below).
- **Keep** `radio ch` on RECON — it's the live scan channel. Fold it compactly into the
  control card header rather than a standalone strip. `_TelemetryCard` is then removed.

### Remove the standalone Netscan button (`_ControlCard` ~main.dart:1803)
- Drop the `Netscan` start toggle. A netscan is started by **tapping an AP in the WiFi
  findings list** → join + port-scan that target (existing `startNetscanOn` path, main.dart:189).
- While a scan runs, the **`_NetscanStatusCard`** (main.dart:1483) carries the **Stop** control
  so the operator is never stranded mid-scan. Add a Stop button there if not already present.
- `_ControlCard` becomes a thin status line (radio ch + a one-line hint), or is removed if it
  no longer holds a control.

### Add sensors block (moved from Settings `_sensorsCard`)
- The pcap-capture and CSI-motion toggles move here as a `SENSORS` block, placed above the
  WiFi/BLE/Hosts findings tabs. Same toggle behavior/commands as today — only the location moves.

---

## SWARM (`_SwarmScreen` ~main.dart:975)

### Add Beacon Cadence (moved + renamed from Settings' Stealth Mode)
- Relocate `_StealthControl` (main.dart:1369) into SWARM. Rename the card header
  `STEALTH MODE` → `BEACON CADENCE`.
- **Fix the phantom "default":** when `bee.beaconPreset == null` (not yet read from the BEE),
  show **Normal** (firmware default, 15 s) as the active/highlighted preset and label
  `BEACON: NORMAL` — never `BEACON: default`. Presets unchanged: Lively / Normal / Stealth / Dark.
- This is a trial placement ("see if it looks good on SWARM"); no other SWARM changes.

---

## STINGER (`_StingerScreen` ~main.dart:1911)

### Fix the stuck RUN button
The USBEE RUN button stays in its "playing" state after the script finishes. Drive the
button's running state off **actual completion**, not a latched local flag:
- A RUN is a one-shot; HID is brought up per-RUN and torn down by the firmware. Completion is
  observable via the Status characteristic **byte 2 bit1 (`hid_usb_installed`)** falling back
  to 0, and/or the command-write future resolving.
- Reset the button to idle when the run completes (bit1 → 0) or on a bounded timeout fallback,
  so it can't hang "playing" forever.

Name stays **STINGER**.

---

## SETTINGS (`_SettingsScreen` ~main.dart:2908)

### Section changes
- **Remove** the `BEE CONFIGURATION` section — both its controls left (Stealth → SWARM,
  sensors → RECON). Drop the now-empty section label.
- **About & Diagnostics**: add the `uptime` + `heap` readout (the device-health stats that
  left RECON).
- Resulting sections: `DEVICE & CONNECTION` · `APP PREFERENCES` · `ABOUT & DIAGNOSTICS`
  (+ uptime/heap) · `DANGER ZONE`.

### Danger Zone reword (`_dangerCard` ~main.dart:3180)
The button counts `bee.friends` (QR-paired **swarm** identities), not the BLE-connected BEE,
so `No paired BEEs` collides with the BLE bond in the operator's head.
- `n == 0` → `No swarm friends paired`
- `n > 0`  → `Unpair all swarm friends (n)`
- Keep the existing note about the BLE bond being an OS-level pairing this app can't clear.

---

## Cleanup

### Remove the temporary connect-error diagnostic
Connects are solid, so pull the scaffolding added while chasing the reconnect bug:
- `ble_service.dart`: remove the `lastConnectError` field and its assignments.
- `main.dart` `_BeePickerPanel`: remove the red `last connect error: …` banner.
- Keep the labelled boundary messages inside `_establish` (they're just exception text, cheap
  and useful in logs) — only the on-screen banner and public field go.

*(The connect fixes themselves — retrying the whole bring-up, and attaching the drop-detector
only after a confirmed connect — stay. They are not part of this cleanup.)*

---

## Testing

- `flutter test` — protocol-parity + widget tests must stay green (widget_test boots the full
  app, so every screen must compile).
- Manual on-tablet smoke per changed tab: RECON rename + AP-tap netscan + Stop; SWARM cadence
  defaults to Normal highlighted; STINGER RUN button returns to idle after a script; Settings
  shows uptime/heap and the reworded Danger Zone; HIVE stats sit below the Queen with meters.

## Risks / notes

- Removing the Netscan button assumes the AP-tap join+scan path is discoverable enough on its
  own — verify the WiFi list rows visibly afford "tap to scan" (add a hint/affordance if not).
- Beacon-cadence default display must not *write* Normal to the BEE on connect (it's already the
  firmware default) — only reflect it in the UI until the real value is read.
