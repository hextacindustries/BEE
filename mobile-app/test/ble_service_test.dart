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
import 'package:shared_preferences/shared_preferences.dart';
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
    SharedPreferences.setMockInitialValues({});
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

  test('ingest records last-seen from ageSeconds', () {
    final o = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([1, 2, 3, 4, 5, 6]),
        rssi: -40, ssid: 'x', ageSeconds: 30, active: false);
    bee.ingest(o);
    final seen = bee.seenAt('wifiAp:01:02:03:04:05:06')!;
    expect(clock.difference(seen).inSeconds, greaterThanOrEqualTo(29));
  });

  test('clearWifiHistory drops non-pinned wifi, keeps pinned + ble', () async {
    final ap = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([1, 2, 3, 4, 5, 6]), ssid: 'a');
    final ap2 = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([7, 7, 7, 7, 7, 7]), ssid: 'b');
    final ble = Observation(kind: ObsKind.bleDev, mac: Uint8List.fromList([9, 9, 9, 9, 9, 9]));
    bee.ingest(ap);
    bee.ingest(ap2);
    bee.ingest(ble);
    await bee.pin(ap);
    await bee.clearWifiHistory();
    expect(bee.observations.where((o) => o.kind == ObsKind.wifiAp).length, 0);
    expect(bee.isPinned('wifiAp:01:02:03:04:05:06'), true);
    expect(bee.observations.any((o) => o.kind == ObsKind.bleDev), true);
  });

  // Defect regression guard: sendCommand's write is unguarded and _command is never nulled
  // on disconnect, so on a dead/disconnected link the write can throw. clearWifiHistory must
  // still clear the local view — "Clear while disconnected: command send no-ops on the wire;
  // the phone still clears its non-pinned view" (spec). No connected characteristic is set up
  // in this test (bee._command stays null throughout, same as every other test here), so this
  // exercises the no-connection path end to end.
  test('clearWifiHistory still clears local view when there is no connected characteristic',
      () async {
    final ap = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([1, 2, 3, 4, 5, 6]), ssid: 'a');
    bee.ingest(ap);
    await expectLater(bee.clearWifiHistory(), completes);
    expect(bee.observations.where((o) => o.kind == ObsKind.wifiAp).length, 0);
  });

  group('netscan passphrase cache (session-only)', () {
    test('remembers a passphrase per SSID and returns it', () {
      bee.rememberNetscanPass('HomeNet', 'hunter2');
      expect(bee.netscanPassFor('HomeNet'), 'hunter2');
      expect(bee.netscanPassFor('Unknown'), isNull);
    });

    test('a blank passphrase clears the remembered entry', () {
      bee.rememberNetscanPass('HomeNet', 'hunter2');
      bee.rememberNetscanPass('HomeNet', '');
      expect(bee.netscanPassFor('HomeNet'), isNull);
    });

    test('is session-only: a fresh BleService starts empty (nothing on disk)', () async {
      bee.rememberNetscanPass('HomeNet', 'hunter2');
      final restarted = BleService();
      await pumpEventQueue();
      expect(restarted.netscanPassFor('HomeNet'), isNull);
    });
  });

  test('a pin survives a simulated app restart (shared_preferences round-trip)', () async {
    final ap = Observation(kind: ObsKind.wifiAp, mac: Uint8List.fromList([1, 2, 3, 4, 5, 6]), ssid: 'a');
    bee.ingest(ap);
    await bee.pin(ap);

    // Simulate an app restart: a fresh BleService reads the SAME mocked SharedPreferences
    // store. Its constructor fires _loadPins() without awaiting it, so drain the event queue
    // (microtasks + the mock platform-channel round trip) until that fire-and-forget load
    // has actually completed before asserting on it.
    final restarted = BleService();
    await pumpEventQueue();

    expect(restarted.isPinned('wifiAp:01:02:03:04:05:06'), true);
    final pins = restarted.pinnedFor(ObsKind.wifiAp);
    expect(pins.length, 1);
    expect(pins.single.key, 'wifiAp:01:02:03:04:05:06');
  });
}
