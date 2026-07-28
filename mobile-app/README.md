# PROJECT BEE — Mobile App (`bee_queen`)

Queen Bee controller for the swarm. Connects via BLE to individual BEEs, decodes their
scan stream + telemetry, and drives their control surface — with a gamified vpet UI.

## Framework

**Flutter** (Dart 3.12+). BLE via `flutter_blue_plus` (pinned to the BSD-licensed 1.x
line — 2.x moved `connect()` behind a paid license, which doesn't fit an open-source
giveaway). State is a `ChangeNotifier` service for now; migrates to Riverpod as screens grow.

## Status

- [x] Protocol layer — byte-for-byte Dart mirror of the firmware wire contract, unit-tested
- [x] BLE client — scan/connect/discover, notify subscriptions, command/config writes
- [x] Home dashboard — scan list, live observations, telemetry, vpet card, control buttons
- [ ] Network graph visualization (interactive)
- [ ] RSSI heatmap
- [x] Directed encrypted messaging + QR pairing — CHAT tab: show/scan pairing QRs, per-friend
      1:1 chat (BEE seals under the pairwise DM key); on-hardware two-device round-trip pending
- [ ] VPet sprite animation
- [ ] Multi-BEE swarm aggregation (currently single-link)
- [ ] Shadow Detection (SHADOW tab) + ambient Find My readout — built, **disabled for the
      DEFCON launch build** behind `kShadowEnabled` in `lib/feature_flags.dart`
      (see [`docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md`](../docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md))

## Build & Run

```bash
flutter pub get
flutter test          # protocol conformance + widget smoke (no device needed)
flutter run           # on a physical Android/iOS device (BLE needs real hardware)
```

> BLE does **not** work on desktop/web/simulators — use a physical phone. Android 12+
> prompts for Nearby Devices; iOS prompts for Bluetooth on first scan.

## Project Structure

```
lib/
├── main.dart               # App entry + home dashboard (v1)
├── protocol/               # THE WIRE CONTRACT — mirrors firmware byte-for-byte
│   ├── gatt.dart           #   GATT service/characteristic UUIDs (= ble_uuids.h)
│   ├── wire.dart           #   command ops + config keys + payload builders (= evt.h/config.h)
│   ├── tlv.dart            #   TLV record decoder (inverse of proto/tlv.cpp)
│   └── chunk.dart          #   ScanStream chunk framing + CRC-16/CCITT (= ble_bridge)
├── models/
│   └── observation.dart    #   decoded scan record + vpet state (= bee_observation_t/vpet_evt_t)
└── services/
    └── ble_service.dart    #   BLE plumbing: scan/connect/notify/write (only file touching fbp)
test/
└── protocol_test.dart      # decodes firmware-shaped bytes; asserts offsets/endianness/CRC
```

## BLE Protocol

The GATT services/characteristics, command op-codes, and config keys are defined
authoritatively on the **firmware** side and documented in
[`firmware/README.md` → Command & Control Surface](../firmware/README.md). The Dart
side under `lib/protocol/` mirrors them; `test/protocol_test.dart` guards that the two
stay in agreement (any drift is a failing test). When the contract changes, update it via
the `protocol-guardian` flow so both sides move together.

## Contributing

See [`CONTRIBUTING.md`](../CONTRIBUTING.md). New features should be modular and must not
break the protocol layer's agreement with the firmware — keep the tests green.

---

Built for DEFCON 2026 🐝
