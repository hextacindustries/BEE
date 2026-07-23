// ShadowAlerts — turns a persistence-engine hit (OBS_SHADOW) into something the operator
// actually notices: a haptic buzz, plus (unless discreet mode is on) a local notification.
//
// This is a counter-surveillance feature: the whole point of the SHADOW tab is telling the
// operator someone is following them. That's exactly the moment a phone lighting up and
// chiming is a liability — it tells the tail they've been made. Discreet mode is what lets
// the operator keep checking without giving anything away, so vibration-only is the safe
// default posture whenever it's on.
//
// Honesty guard: only stable-identifier and tracker-tier hits page the operator at all
// (Observation.shadowIsHeadline already excludes `randomized` — see models/observation.dart).
// A randomized MAC is normal background noise; alerting on it would train the operator to
// ignore real hits. This class trusts that gate and does nothing further to second-guess it,
// but the early return below is what actually enforces it here.
import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter_local_notifications/flutter_local_notifications.dart';

import '../models/observation.dart';

class ShadowAlerts {
  ShadowAlerts._() {
    showNotification = _defaultShowNotification;
  }
  static final ShadowAlerts instance = ShadowAlerts._();

  static const _channelId = 'bee_shadow';
  static const _dedupeWindow = Duration(minutes: 5);

  final FlutterLocalNotificationsPlugin _plugin = FlutterLocalNotificationsPlugin();

  /// When true: haptic only, no notification, no sound, no screen wake — so reacting to a
  /// shadow hit doesn't visibly tip off whoever is doing the shadowing. Wired to a SETTINGS
  /// toggle in a later task; defaults off (a fresh install should notify like anything else).
  bool discreet = false;

  // MAC -> last time we alerted on it, so a device that's still around doesn't re-buzz the
  // operator every scan cycle.
  final Map<String, DateTime> _lastAlerted = {};

  bool _initialized = false;

  /// Result of the last `POST_NOTIFICATIONS` request. Defaults to true (assume it'll work)
  /// so onShadow doesn't silently skip notifying before init() has run, and so iOS — where
  /// there's no Android permission plugin to ask — behaves as before. Once init() runs on
  /// Android 13+ and the user has declined, this flips to false and onShadow stops attempting
  /// `show()` at all rather than throwing on every real shadow hit.
  bool _notificationsPermitted = true;

  /// Test seam: the real haptic call. Overridden in tests with a spy so the honesty guard,
  /// de-dupe, and discreet-mode gating can be asserted without a platform channel.
  Future<void> Function() haptic = HapticFeedback.heavyImpact;

  /// Test seam: posts the local notification. Defaults (set in the constructor) to
  /// [_defaultShowNotification]; overridden in tests with a spy for the same reason as
  /// [haptic].
  late Future<void> Function(Observation o) showNotification;

  Future<void> _defaultShowNotification(Observation o) => _plugin.show(
        id: o.macString.hashCode,
        title: 'Something is shadowing you',
        body: '${o.shadowHeadline} · seen at ${o.shadowLocations} locations',
        notificationDetails: const NotificationDetails(
          android: AndroidNotificationDetails(
            _channelId,
            'Shadow alerts',
            channelDescription: 'Alerts when a device appears to be persistently following you.',
            importance: Importance.high,
            priority: Priority.high,
            playSound: false,
            enableVibration: false, // HapticFeedback above already covers vibration.
          ),
        ),
      );

  /// Test seam: clock used for de-dupe-window comparisons. Overridden in tests so the 5-minute
  /// window can be exercised without a real 5-minute wait.
  DateTime Function() now = DateTime.now;

  Future<void> init() async {
    if (_initialized) return;
    _initialized = true;

    const androidSettings = AndroidInitializationSettings('@mipmap/ic_launcher');
    await _plugin.initialize(
      settings: const InitializationSettings(android: androidSettings),
    );

    // High importance so it can heads-up/pop, but no sound at the channel level — channel
    // sound/vibration settings are locked in Android once the channel is first created, so
    // this has to be right from the start rather than toggled later.
    final androidPlugin =
        _plugin.resolvePlatformSpecificImplementation<AndroidFlutterLocalNotificationsPlugin>();
    await androidPlugin?.createNotificationChannel(const AndroidNotificationChannel(
      _channelId,
      'Shadow alerts',
      description: 'Alerts when a device appears to be persistently following you.',
      importance: Importance.high,
      playSound: false,
    ));
    // Capture the result: on Android 13+ a denied prompt means show() will throw if we try
    // anyway. A null result (non-Android platforms, or the plugin not resolving) is treated
    // as permitted since there's nothing to have been denied.
    final granted = await androidPlugin?.requestNotificationsPermission();
    _notificationsPermitted = granted ?? true;
  }

  /// Called with every decoded shadow observation. Returns immediately unless the tier is
  /// trustworthy enough to alarm on (the honesty guard) — a `randomized`-tier hit must never
  /// produce a notification or a vibration.
  void onShadow(Observation o) {
    if (!o.shadowIsHeadline) return;

    final mac = o.macString;
    final nowTime = now();
    final last = _lastAlerted[mac];
    if (last != null && nowTime.difference(last) < _dedupeWindow) return;
    _lastAlerted[mac] = nowTime;

    haptic();

    if (discreet) return; // haptic only — no notification, no sound, no screen wake.
    if (!_notificationsPermitted) return; // denied at init — don't even attempt show().

    // A failed notification (e.g. permission revoked after init, or a transient platform
    // error) must degrade to haptic-only rather than surface as an unhandled Future
    // rejection — the haptic above has already fired regardless of what happens here.
    try {
      showNotification(o).catchError((_) {});
    } catch (_) {
      // Synchronous throw from a test double or platform shim — swallow for the same reason.
    }
  }
}
