// Smoke test: the app boots straight to the HIVE home (Queen visible) with the BEE-picker panel,
// no BLE adapter required and no pre-connect lockout screen.
import 'dart:typed_data';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shared_preferences/shared_preferences.dart';
import 'package:bee_queen/main.dart';
import 'package:bee_queen/models/observation.dart';

Observation _wifiObs(int lastByte, {required bool active, int rssi = -50}) => Observation(
      kind: ObsKind.wifiAp,
      mac: Uint8List.fromList([0xAA, 0xAA, 0xAA, 0xAA, 0xAA, lastByte]),
      rssi: rssi,
      active: active,
      ssid: 'AP-$lastByte',
    );

void main() {
  // Force the lazily-constructed global `bee` (and its periodic peer-reaper Timer) into
  // existence here, outside any testWidgets' FakeAsync zone. Whichever test touched `bee`
  // first would otherwise "own" that Timer in its fake-async zone and fail the
  // no-pending-timers invariant at its own end, even though the real owner (the boot test
  // below) disposes it for the whole suite.
  setUpAll(() {
    SharedPreferences.setMockInitialValues({});
    bee; // force construction now, in the real (non-fake-async) zone
  });

  // Runs before the boot smoke test below (order matters: that test disposes the global
  // `bee`, and SectionedObsList's pin/ingest calls would throw on a disposed ChangeNotifier
  // if they ran after it).
  testWidgets('SectionedObsList routes Pinned/Active/Seen in order, one row per device',
      (tester) async {
    final pinnedLive = _wifiObs(0x01, active: true);
    final activeObs = _wifiObs(0x02, active: true);
    final seenObs = _wifiObs(0x03, active: false);

    bee.ingest(pinnedLive);
    await bee.pin(pinnedLive);
    bee.ingest(activeObs);
    bee.ingest(seenObs);

    await tester.pumpWidget(MaterialApp(
      home: Scaffold(
        body: SectionedObsList(
          items: [pinnedLive, activeObs, seenObs],
          pinKind: ObsKind.wifiAp,
          empty: 'No WiFi findings yet.',
          clearTitle: 'Clear seen WiFi networks?',
          clearBody: 'Pinned networks are kept.',
          onClear: () async {},
        ),
      ),
    ));

    final pinnedHeader = find.text('📌 PINNED');
    final activeHeader = find.text('● ACTIVE');
    final seenHeader = find.text('○ SEEN');
    expect(pinnedHeader, findsOneWidget);
    expect(activeHeader, findsOneWidget);
    expect(seenHeader, findsOneWidget);

    // Section headers render top-to-bottom in Pinned, Active, Seen order.
    final pinnedY = tester.getTopLeft(pinnedHeader).dy;
    final activeY = tester.getTopLeft(activeHeader).dy;
    final seenY = tester.getTopLeft(seenHeader).dy;
    expect(pinnedY, lessThan(activeY));
    expect(activeY, lessThan(seenY));

    // Pinned wins: each device appears exactly once, in its one home section.
    expect(find.text('AP-1'), findsOneWidget);
    expect(find.text('AP-2'), findsOneWidget);
    expect(find.text('AP-3'), findsOneWidget);

    await bee.unpin('wifiAp:AA:AA:AA:AA:AA:01');
    // NOTE: do not dispose `bee` here — it's the same lazily-constructed global singleton
    // the next test (boot smoke test) renders against, and disposing a ChangeNotifier makes
    // it unusable. The boot test disposes it once, for the whole suite, at the very end.
  });

  testWidgets('boots to HIVE home with a BEE picker', (tester) async {
    await tester.pumpWidget(const QueenApp());
    // HIVE is the home screen even with nothing connected…
    expect(find.text('HIVE'), findsWidgets);
    // …and the lower-half picker offers to find a BEE.
    expect(find.text('SELECT A BEE'), findsOneWidget);
    // The global `bee` singleton starts a periodic peer-reaper Timer in its
    // constructor; cancel it before the test ends so it isn't left pending.
    bee.dispose();
  });
}
