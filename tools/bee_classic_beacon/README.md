# BEE classic-skimmer test beacon — the negative test

A spare-**original-ESP32** sketch that makes a board discoverable over **Bluetooth
Classic (BR/EDR)** under the name `HC-05` — exactly how a real card-skimmer serial
module presents itself. Its job is to prove, on real hardware, that PROJECT BEE
**cannot** see a genuine classic skimmer.

This is the honest other half of [`bee_test_beacon`](../bee_test_beacon/) (BLE). That
one advertises the `HC-05` *name over BLE*, which the BEE's BLE-only scanner can match
— proving the matcher logic. This one is a *real* classic device, which the BEE
**cannot hear at all.**

## Why the BEE can't see it (this is the point, not a bug)

The BEE is a **Seeed Xiao ESP32-S3**. The S3 is **BLE-only silicon** — it has no
Bluetooth Classic (BR/EDR) radio and cannot run a classic inquiry scan. Only the
*original* ESP32 has BR/EDR. So a genuine HC-05/HC-06 skimmer module (which is a
classic serial bridge, not BLE) is **invisible to the BEE**, and no firmware change on
an S3 can fix that. This beacon demonstrates the wall.

## Run the negative test

You need an **original ESP32** (esp32dev) — an S3/C3 will intentionally fail to build,
because it has no Bluetooth Classic (that failure *is* the finding).

```bash
cd tools/bee_classic_beacon
pio run -t upload            # add --upload-port COMxx if needed
pio device monitor -b 115200 # heartbeat: "still advertising HC-05 over classic BR/EDR"
```

**What to observe:**

- **On your phone:** open Bluetooth settings and scan. You **should** see `HC-05` in
  the device list — proof the beacon really is discoverable over classic BR/EDR.
- **On the BEE (app RECON/threats, or serial `ble_scan sniffs`):** **nothing.** No
  CARD SKIMMER alert, no new sniff for this device. Silence is the expected,
  correct result — it's the BEE honestly not hearing a radio it doesn't have.

Run it alongside the BLE `bee_test_beacon` for the full contrast: the BLE `HC-05`
lights up CARD SKIMMER; this classic `HC-05`, sitting right next to it, does not.

## What this tells the product

The most common real skimmer modules are classic BR/EDR, so the BEE's skimmer
detector — BLE-only by silicon — will miss them. Options, in order of cost:

1. **Scope the claim honestly:** "detects BLE-based skimmer signatures." True of every
   BLE-only detector, phones included; you're not uniquely limited.
2. **Add classic hardware:** a BR/EDR-capable ESP32 as a co-processor doing inquiry and
   reporting hits to the S3 — a real hardware revision. The board you flashed this to is
   a fine prototype for that role.
3. **Drop the CARD SKIMMER headline:** over-broad on BLE (any `HC-05`-named device
   trips it) and blind on classic — arguably more liability than feature.

Decide #1 vs #2 with the contrarian and buyer before spending a board revision.
