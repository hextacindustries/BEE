// Regression tripwire for the startup discreet-alerts restore path (main.dart's
// restoreDiscreetPreference). Without this, a refactor that reorders the awaits in main() or
// drops the prefs read entirely would still compile, analyze clean, and pass the rest of the
// suite with zero signal — silently reverting a fresh launch to loud alerts.
import 'package:flutter_test/flutter_test.dart';
import 'package:shared_preferences/shared_preferences.dart';
import 'package:bee_queen/main.dart';
import 'package:bee_queen/services/shadow_alerts.dart';

void main() {
  setUp(() {
    // Reset to the documented default before each case so cases don't leak state into
    // each other via the ShadowAlerts singleton.
    ShadowAlerts.instance.discreet = false;
  });

  group('restoreDiscreetPreference', () {
    test('a stored true restores discreet to true', () async {
      SharedPreferences.setMockInitialValues({'discreet_alerts': true});

      await restoreDiscreetPreference();

      expect(ShadowAlerts.instance.discreet, isTrue);
    });

    test('a stored false restores discreet to false', () async {
      SharedPreferences.setMockInitialValues({'discreet_alerts': false});
      ShadowAlerts.instance.discreet = true; // prove the restore actually flips it back

      await restoreDiscreetPreference();

      expect(ShadowAlerts.instance.discreet, isFalse);
    });

    test('an absent key leaves the default (false)', () async {
      SharedPreferences.setMockInitialValues({});

      await restoreDiscreetPreference();

      expect(ShadowAlerts.instance.discreet, isFalse);
    });
  });

  group('findMyReadout', () {
    test('zero reads as none', () {
      expect(findMyReadout(0), 'Find My nearby: none');
    });
    test('non-zero shows the count', () {
      expect(findMyReadout(3), 'Find My nearby: 3');
    });
  });
}
