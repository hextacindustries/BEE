import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/queen_mood.dart';

void main() {
  group('resolveQueenPose priority', () {
    test('disconnected is always sleepy, even if other flags set', () {
      expect(
          resolveQueenPose(
              connected: false,
              sulking: true,
              happy: true,
              threatActive: true,
              discovering: true),
          QueenPose.sleepy);
    });

    test('sulking outranks happy and threat', () {
      expect(
          resolveQueenPose(
              connected: true,
              sulking: true,
              happy: true,
              threatActive: true,
              discovering: false),
          QueenPose.angry);
    });

    test('happy (pet) briefly overrides a live threat', () {
      expect(
          resolveQueenPose(
              connected: true,
              sulking: false,
              happy: true,
              threatActive: true,
              discovering: false),
          QueenPose.happy);
    });

    test('threat outranks discovery', () {
      expect(
          resolveQueenPose(
              connected: true,
              sulking: false,
              happy: false,
              threatActive: true,
              discovering: true),
          QueenPose.thinking);
    });

    test('nothing happening is neutral', () {
      expect(
          resolveQueenPose(
              connected: true,
              sulking: false,
              happy: false,
              threatActive: false,
              discovering: false),
          QueenPose.neutral);
    });
  });

  group('captions', () {
    test('thinking caption depends on reason', () {
      expect(queenCaption(QueenPose.thinking, ThinkReason.threat),
          'threat on the network');
      expect(queenCaption(QueenPose.thinking, ThinkReason.discoveryNetwork),
          'new network spotted');
      expect(queenCaption(QueenPose.thinking, ThinkReason.discoveryDevice),
          'new device spotted');
    });
    test('non-thinking poses ignore reason', () {
      expect(queenCaption(QueenPose.neutral, ThinkReason.threat), 'all quiet');
      expect(queenCaption(QueenPose.sleepy, ThinkReason.discoveryNetwork),
          'sleeping');
    });
  });

  group('QueenMoodTracker petting', () {
    test('a pet makes her happy, and it decays back to neutral', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      expect(t.pet(t0), PetResult.happy);
      expect(t.stateAt(t0, connected: true).pose, QueenPose.happy);
      // still happy inside the hold window
      expect(
          t
              .stateAt(t0.add(const Duration(seconds: 3)), connected: true)
              .pose,
          QueenPose.happy);
      // decayed after the hold
      expect(
          t
              .stateAt(t0.add(const Duration(seconds: 5)), connected: true)
              .pose,
          QueenPose.neutral);
    });

    test('over-petting in the window makes her angry and locks out pets', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      // 5 pets = happy; the 6th within the window trips anger
      for (var i = 0; i < 5; i++) {
        expect(t.pet(t0.add(Duration(milliseconds: 200 * i))), PetResult.happy);
      }
      expect(t.pet(t0.add(const Duration(seconds: 1))), PetResult.angered);
      expect(t.stateAt(t0.add(const Duration(seconds: 1)), connected: true).pose,
          QueenPose.angry);
      // a pet while sulking is ignored (does not extend or reset to happy)
      expect(t.pet(t0.add(const Duration(seconds: 2))), PetResult.ignored);
      expect(t.stateAt(t0.add(const Duration(seconds: 2)), connected: true).pose,
          QueenPose.angry);
      // sulk clears (~5s) → neutral, and petting works again
      final after = t0.add(const Duration(seconds: 7));
      expect(t.stateAt(after, connected: true).pose, QueenPose.neutral);
      expect(t.pet(after), PetResult.happy);
    });

    test('slow petting never angers her (window prunes old taps)', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      for (var i = 0; i < 10; i++) {
        // one pet every 2s — never >5 inside a 5s window
        expect(t.pet(t0.add(Duration(seconds: 2 * i))), PetResult.happy);
      }
    });
  });

  group('QueenMoodTracker observations', () {
    // mirrors main.dart's _discoveryKind, but keyed off the test's name prefix
    DiscoveryKind? classify(String key) {
      switch (key.split(':').first) {
        case 'wifiAp':
          return DiscoveryKind.network;
        case 'bleDev':
        case 'wifiSta':
          return DiscoveryKind.device;
        default:
          return null;
      }
    }

    test('first observe seeds without firing discovery', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(
          obsKeys: {'wifiAp:AA', 'wifiAp:BB'},
          anomalySignature: 0,
          now: t0,
          classify: classify);
      expect(t.stateAt(t0, connected: true).pose, QueenPose.neutral);
    });

    test('a newly-seen device blips "device" thinking, then decays', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(obsKeys: {'wifiAp:AA'}, anomalySignature: 0, now: t0, classify: classify);
      // a new BLE device appears
      final t1 = t0.add(const Duration(seconds: 1));
      t.observe(
          obsKeys: {'wifiAp:AA', 'bleDev:CC'},
          anomalySignature: 0,
          now: t1,
          classify: classify);
      final s = t.stateAt(t1, connected: true);
      expect(s.pose, QueenPose.thinking);
      expect(s.reason, ThinkReason.discoveryDevice);
      // decays after the blip
      expect(
          t
              .stateAt(t1.add(const Duration(seconds: 4)), connected: true)
              .pose,
          QueenPose.neutral);
    });

    test('a newly-seen AP blips "network" thinking', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(obsKeys: {'bleDev:CC'}, anomalySignature: 0, now: t0, classify: classify);
      final t1 = t0.add(const Duration(seconds: 1));
      t.observe(
          obsKeys: {'bleDev:CC', 'wifiAp:AA'},
          anomalySignature: 0,
          now: t1,
          classify: classify);
      expect(t.stateAt(t1, connected: true).reason,
          ThinkReason.discoveryNetwork);
    });

    test('a new network outranks a new device in the caption', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(obsKeys: {'wifiAp:AA'}, anomalySignature: 0, now: t0, classify: classify);
      final t1 = t0.add(const Duration(seconds: 1));
      // a new AP and a new BLE device appear together
      t.observe(
          obsKeys: {'wifiAp:AA', 'wifiAp:BB', 'bleDev:CC'},
          anomalySignature: 0,
          now: t1,
          classify: classify);
      expect(t.stateAt(t1, connected: true).reason,
          ThinkReason.discoveryNetwork);
    });

    test('an unclassified new key (e.g. port/CSI) does not blip', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(obsKeys: {'wifiAp:AA'}, anomalySignature: 0, now: t0, classify: classify);
      final t1 = t0.add(const Duration(seconds: 1));
      t.observe(
          obsKeys: {'wifiAp:AA', 'port:EE'},
          anomalySignature: 0,
          now: t1,
          classify: classify);
      expect(t.stateAt(t1, connected: true).pose, QueenPose.neutral);
    });

    test('re-seeing known devices does not re-fire discovery', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(obsKeys: {'wifiAp:AA'}, anomalySignature: 0, now: t0, classify: classify);
      final t1 = t0.add(const Duration(seconds: 1));
      t.observe(obsKeys: {'wifiAp:AA'}, anomalySignature: 0, now: t1, classify: classify);
      expect(t.stateAt(t1, connected: true).pose, QueenPose.neutral);
    });

    test('a threat holds thinking and outranks a concurrent discovery blip', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.observe(obsKeys: {'wifiAp:AA'}, anomalySignature: 0, now: t0, classify: classify);
      final t1 = t0.add(const Duration(seconds: 1));
      // new device + an anomaly arrive together
      t.observe(
          obsKeys: {'wifiAp:AA', 'bleDev:CC', 'anomaly:DD'},
          anomalySignature: 1,
          now: t1,
          classify: classify);
      final s = t.stateAt(t1, connected: true);
      expect(s.pose, QueenPose.thinking);
      expect(s.reason, ThinkReason.threat);
      // still held a few seconds later (past the discovery blip)
      expect(
          t.stateAt(t1.add(const Duration(seconds: 3)), connected: true).reason,
          ThinkReason.threat);
    });

    test('disconnected always sleeps regardless of tracked state', () {
      final t = QueenMoodTracker();
      final t0 = DateTime(2026, 8, 3, 12);
      t.pet(t0);
      expect(t.stateAt(t0, connected: false).pose, QueenPose.sleepy);
    });
  });
}
