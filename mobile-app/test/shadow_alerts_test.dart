// Coverage for the three behaviors ShadowAlerts exists to provide:
//  - honesty guard: a randomized/corrupt-tier hit must never haptic or notify.
//  - 5-minute per-MAC de-dupe: a second hit inside the window is suppressed; one after
//    the window fires again.
//  - discreet mode: vibration only, no notification.
//
// Uses the injectable `haptic` / `showNotification` / `now` seams on ShadowAlerts so none
// of this touches a real platform channel.
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/models/observation.dart';
import 'package:bee_queen/services/shadow_alerts.dart';

Observation _shadowObs({
  required int mac,
  PersistTier tier = PersistTier.stable,
}) {
  return Observation(
    kind: ObsKind.shadow,
    mac: Uint8List.fromList([0, 0, 0, 0, 0, mac]),
    shadowTier: tier.index,
    shadowWindows: 3,
    shadowLocations: 2,
    shadowScore: 200,
    shadowFirstMs: 0,
  );
}

void main() {
  late ShadowAlerts alerts;
  late int hapticCalls;
  late List<Observation> notified;
  late DateTime clock;

  setUp(() {
    alerts = ShadowAlerts.instance;
    hapticCalls = 0;
    notified = [];
    clock = DateTime(2026, 1, 1, 12, 0, 0);

    alerts.discreet = false;
    alerts.haptic = () async {
      hapticCalls++;
    };
    alerts.showNotification = (o) async {
      notified.add(o);
    };
    alerts.now = () => clock;
  });

  group('honesty guard', () {
    test('randomized tier produces no haptic and no notification', () {
      alerts.onShadow(_shadowObs(mac: 0x01, tier: PersistTier.randomized));

      expect(hapticCalls, 0);
      expect(notified, isEmpty);
    });

    test('corrupt/unknown tier byte degrades to randomized: no alert', () {
      final corrupt = Observation(
        kind: ObsKind.shadow,
        mac: Uint8List.fromList([0, 0, 0, 0, 0, 0x02]),
        shadowTier: 99, // out of range -> Observation.tier degrades to randomized
        shadowWindows: 3,
        shadowLocations: 2,
        shadowScore: 200,
      );

      alerts.onShadow(corrupt);

      expect(hapticCalls, 0);
      expect(notified, isEmpty);
    });

    test('stable tier does alert (sanity check the guard is not blocking everything)', () {
      alerts.onShadow(_shadowObs(mac: 0x03, tier: PersistTier.stable));

      expect(hapticCalls, 1);
      expect(notified, hasLength(1));
    });
  });

  group('5-minute per-MAC de-dupe', () {
    test('second hit for the same MAC inside the window does not re-alert', () {
      final obs = _shadowObs(mac: 0x10, tier: PersistTier.tracker);

      alerts.onShadow(obs);
      expect(hapticCalls, 1);
      expect(notified, hasLength(1));

      clock = clock.add(const Duration(minutes: 4));
      alerts.onShadow(obs);

      expect(hapticCalls, 1, reason: 'still inside the 5-minute window');
      expect(notified, hasLength(1));
    });

    test('a hit after the window elapses re-alerts', () {
      final obs = _shadowObs(mac: 0x11, tier: PersistTier.tracker);

      alerts.onShadow(obs);
      expect(hapticCalls, 1);

      clock = clock.add(const Duration(minutes: 5, seconds: 1));
      alerts.onShadow(obs);

      expect(hapticCalls, 2, reason: 'outside the 5-minute window, should re-alert');
      expect(notified, hasLength(2));
    });
  });

  group('discreet mode', () {
    test('discreet mode fires haptic only, no notification', () {
      alerts.discreet = true;

      alerts.onShadow(_shadowObs(mac: 0x20, tier: PersistTier.stable));

      expect(hapticCalls, 1);
      expect(notified, isEmpty);
    });
  });

  group('background service lifecycle', () {
    late bool running;
    late int startCalls;
    late int stopCalls;

    setUp(() {
      running = false;
      startCalls = 0;
      stopCalls = 0;
      alerts.isRunningService = () async => running;
      alerts.startService = ({
        required notificationTitle,
        required notificationText,
        required callback,
      }) async {
        startCalls++;
        running = true;
      };
      alerts.stopService = () async {
        stopCalls++;
        running = false;
      };
    });

    test('start when not running actually starts', () async {
      await alerts.startBackgroundService();

      expect(startCalls, 1);
      expect(running, isTrue);
    });

    test('a second start while running does not double-start', () async {
      await alerts.startBackgroundService();
      await alerts.startBackgroundService();

      expect(startCalls, 1, reason: 'already running — must not start again');
    });

    test('stop when running stops', () async {
      await alerts.startBackgroundService();
      await alerts.stopBackgroundService();

      expect(stopCalls, 1);
      expect(running, isFalse);
    });

    test('stop when not running is a no-op', () async {
      await alerts.stopBackgroundService();

      expect(stopCalls, 0);
    });
  });
}
