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
  ShadowAlerts._();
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
    await androidPlugin?.requestNotificationsPermission();
  }

  /// Called with every decoded shadow observation. Returns immediately unless the tier is
  /// trustworthy enough to alarm on (the honesty guard) — a `randomized`-tier hit must never
  /// produce a notification or a vibration.
  void onShadow(Observation o) {
    if (!o.shadowIsHeadline) return;

    final mac = o.macString;
    final now = DateTime.now();
    final last = _lastAlerted[mac];
    if (last != null && now.difference(last) < _dedupeWindow) return;
    _lastAlerted[mac] = now;

    HapticFeedback.heavyImpact();

    if (discreet) return; // haptic only — no notification, no sound, no screen wake.

    _plugin.show(
      id: mac.hashCode,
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
  }
}
