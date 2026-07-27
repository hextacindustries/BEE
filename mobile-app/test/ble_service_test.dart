// Coverage for BleService.ingest under the DEFCON launch build (kShadowEnabled off):
//  - a shadow observation is dropped — not stored, no alert;
//  - a Find My (bleAirtag) sighting is dropped — not counted, and crucially NOT logged as a
//    threat (it must not fall through to the alert stream);
//  - a non-Find-My anomaly (Flipper) still lands in the threat stream (flag-independent).
// Uses the injectable `now` seam and the `ingest` test hook so nothing touches BLE.
//
// The Find My "counted ambiently" cases these replaced only hold when kShadowEnabled is true;
// with the flag a compile-time const false for launch, the shipped contract is that Find My is
// dropped. See docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md.
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/models/observation.dart';
import 'package:bee_queen/protocol/tlv.dart';
import 'package:bee_queen/services/ble_service.dart';

// Build a decoded BLE-anomaly Observation (TLV_ANOM, subtype 5=airtag / 6=flipper),
// mirroring the byte layout used in protocol_test.dart.
Observation bleAnom(int subtype) => decodeTlv(
      Uint8List.fromList([
        0x06, 0x0C, //
        0x11, 0x22, 0x33, 0x44, 0x55, subtype, // BLE device MAC (last byte varies the address)
        0x00, 0x00, // flags 0
        0x00, // channel 0
        0xC0, // rssi -64
        subtype, //
        0x00, //
      ]),
      0,
    ).obs!;

// Build a decoded TLV_SHADOW Observation (type=0x07): mac[6], rssi, tier, windows, locations,
// score, first_ms(LE u32). tier=2 is tracker (a headline-eligible tier).
Observation shadowHit() => decodeTlv(
      Uint8List.fromList([
        0x07, 15,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, // mac
        0xD7, // rssi -41
        2, // tier = tracker
        4, // windows
        2, // locations
        200, // score
        0x40, 0xE2, 0x01, 0x00, // first_ms = 123456
      ]),
      0,
    ).obs!;

void main() {
  late BleService bee;
  late DateTime clock;

  setUp(() {
    bee = BleService();
    clock = DateTime(2026, 1, 1, 12, 0, 0);
    bee.now = () => clock;
  });

  group('CYT rollback: ingest gating (kShadowEnabled off)', () {
    test('a shadow observation is dropped — not stored, no alert', () {
      bee.ingest(shadowHit());
      expect(bee.shadows, isEmpty);
      expect(bee.alerts, isEmpty);
    });

    test('a Find My anomaly is dropped — not counted, not logged as a threat', () {
      bee.ingest(bleAnom(5)); // airtag
      expect(bee.findMyNearby, 0);
      expect(bee.alerts, isEmpty);
    });
  });

  test('a non-Find-My anomaly still lands in the threat stream', () {
    bee.ingest(bleAnom(6)); // flipper
    expect(bee.alerts.length, 1);
    expect(bee.findMyNearby, 0);
  });
}
