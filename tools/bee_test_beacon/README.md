# BEE test beacon — BLE threat-detection bench check

A spare-ESP32 sketch that impersonates, over BLE, the four devices PROJECT BEE's
`ble_scan` is built to flag — so you can prove the detectors fire without owning a
real skimmer, Flipper, AirTag, or Flock camera.

It only sets a BLE **advertised name** and **manufacturer-data bytes**. It does not
skim, track, capture, or attack anything — it just *looks like* those devices to a
detector. Pure bench validation of your own product.

## What it advertises

Signatures are kept in lockstep with `firmware-idf/src/mod_idf/ble_scan_idf.cpp`
(`classify_ble`) and `firmware/src/core/evt.h` (`anom_subtype_t`):

| Beacon | What it sets | BEE app headline |
|---|---|---|
| SKIMMER | complete local name exactly `HC-05` | **CARD SKIMMER** |
| FLIPPER | manufacturer company ID `0x0FBA` | **FLIPPER ZERO** |
| AIRTAG  | Apple mfg `0x004C`, payload byte[2] = `0x12` (offline-finding) | *Find My nearby: N* (ambient) |
| FLOCK   | XUNTONG mfg `0x09C8`, payload contains `TN` | **FLOCK CAMERA** |

> **AIRTAG is detection-only / ambient, not a threat.** The BEE still detects Apple Find My
> beacons, but it no longer raises a threat headline for them — it feeds a quiet, approximate
> "Find My nearby: N" count on the Alerts dashboard instead (addresses rotate, so the count is
> a rough indicator; the BEE makes no claim to identify a specific tag or tell your own gear
> from a stranger's). So this beacon exercises **ambient detection**, not a threat alert.
> SKIMMER / FLIPPER / FLOCK still raise real threat headlines.

By default one board **cycles all four**, ~6 s each. To run several boards as four
distinct simultaneous "devices," set `#define FIXED_SIG` in `src/main.cpp` to `0..3`
and flash one board per signature.

## Flash it

**PlatformIO** (matches the firmware workflow):

```bash
cd tools/bee_test_beacon
pio run -t upload            # add --upload-port COMxx if needed
pio device monitor -b 115200 # optional: watch which signature is live
```

Set `board` in `platformio.ini` to the ESP32 you grabbed (default `esp32dev`).

**Arduino IDE:** copy `src/main.cpp` into a sketch named `bee_test_beacon.ino`,
install **NimBLE-Arduino** (Library Manager, by h2zero, 1.4.x), pick your board, upload.

## What to watch on the BEE

- **App:** RECON → threats, or SWARM → ACTIVE THREATS / the Alerts dashboard. Each threat
  signature (SKIMMER / FLIPPER / FLOCK) should raise its headline above as the beacon cycles;
  the AIRTAG signature instead bumps the ambient "Find My nearby: N" line on the dashboard.
- **BEE serial:** `registry: ble_scan {"sniffs":N …}` — the `sniffs` counter ticks up
  when a signature is matched.

Because one board reuses one BLE address, the four fire **in sequence**; the Alerts
history keeps all four (it survives MAC-dedup), while the deduped device row shows the
latest. Flash the `FIXED_SIG` per-board variant if you want four rows at once.

## Persistence-engine test mode

Set `#define PERSIST_MODE 1` in `src/main.cpp` to turn the beacon into a **persistence**
target instead of a threat-signature cycler. It advertises a **fixed public BLE address**
(never rotates) with the stable name `BEE-PERSIST-01`, so a BEE's `mod/persist` classifies it
`TIER_STABLE` and accrues time-persistence. To also accrue **location**-persistence (needed for
a shadow alert), give it a second vantage point: carry the BEE between two Wi-Fi areas (the
AP-fingerprint changes → new location), or run **two BEEs** in one swarm and let both see the
beacon (each BEE is a distinct location). A stationary single BEE will time-persist it but never
cross the location threshold — by design.

## Two honest caveats (they double as findings)

1. **A real HC-05/HC-06 skimmer module is Bluetooth *Classic* (BR/EDR), not BLE.**
   BEE's scanner is a BLE-only observer, so it would **not see a genuine classic HC-05
   skimmer at all.** This beacon advertises the `HC-05` *name over BLE*, which proves the
   matcher logic — not end-to-end field detection of a real classic-Bluetooth skimmer.
2. **The `HC-05` name match is broad.** Any BLE device advertising exactly `HC-05` trips
   it, and that's the factory-default name on countless hobby Bluetooth modules — so
   expect false positives in the wild. Good to know before you trust the alert.
