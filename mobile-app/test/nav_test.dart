// Guards the DEFCON launch contract: the SHADOW tab is hidden while kShadowEnabled is off,
// and the fixed nav index scheme is preserved so re-enabling is a pure flag flip.
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/feature_flags.dart';
import 'package:bee_queen/main.dart';

void main() {
  test('kShadowEnabled is off for the launch build', () {
    expect(kShadowEnabled, isFalse);
  });

  group('bottomNavItems', () {
    test('omits SHADOW when the shadow feature is disabled', () {
      final labels = bottomNavItems().map((e) => e.label).toList();
      expect(labels.contains('SHADOW'), isFalse);
      expect(labels, ['HIVE', 'SWARM', 'RECON', 'CHAT', 'SETTINGS']);
    });

    test('keeps the fixed index scheme (SETTINGS stays 5)', () {
      final settings = bottomNavItems().firstWhere((e) => e.label == 'SETTINGS');
      expect(settings.index, 5);
    });
  });
}
