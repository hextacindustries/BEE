// Coverage for the Find My ambient-demotion routing in BleService:
//  - a Find My (bleAirtag) sighting is NOT added to the threat-alert stream;
//  - it IS counted by findMyNearby;
//  - a non-Find-My anomaly (Flipper) still lands in the alert stream;
//  - presence entries older than the TTL drop out of the count.
// Uses the injectable `now` seam and the `ingest` test hook so nothing touches BLE.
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

void main() {
  late BleService bee;
  late DateTime clock;

  setUp(() {
    bee = BleService();
    clock = DateTime(2026, 1, 1, 12, 0, 0);
    bee.now = () => clock;
  });

  test('Find My sighting is counted ambiently, not added to the threat stream', () {
    bee.ingest(bleAnom(5)); // airtag
    expect(bee.alerts, isEmpty);
    expect(bee.findMyNearby, 1);
  });

  test('a non-Find-My anomaly still lands in the threat stream', () {
    bee.ingest(bleAnom(6)); // flipper
    expect(bee.alerts.length, 1);
    expect(bee.findMyNearby, 0);
  });

  test('presence entries expire from the count after the TTL', () {
    bee.ingest(bleAnom(5));
    expect(bee.findMyNearby, 1);
    clock = clock.add(const Duration(minutes: 3)); // past the 2-minute TTL
    expect(bee.findMyNearby, 0);
  });
}
