// The Queen's ambient mood — app-side, decoupled from the firmware vpet mood.
//
// She is neutral at rest and only leaves neutral for a nameable reason:
// petting (happy / angry) or network events (a held "thinking" on threats, a
// brief "thinking" blip on a newly-seen device or network). See
// docs/superpowers/specs/2026-08-03-queen-ambient-mood-design.md.
//
// Pure Dart (no Flutter imports) so the timing/priority logic is unit-testable.

enum QueenPose { sleepy, neutral, happy, angry, thinking }

/// Why she's thinking — drives the caption when the pose is [QueenPose.thinking].
enum ThinkReason { none, threat, discoveryNetwork, discoveryDevice }

/// What kind of thing a newly-seen observation is, for the discovery caption.
/// The caller ([QueenMoodTracker.observe]'s `classify`) maps its own
/// observation kinds onto this; anything it maps to `null` doesn't blip.
enum DiscoveryKind { network, device }

/// What a pet did, so the UI can play the heart only on a genuine happy pet.
enum PetResult { ignored, happy, angered }

/// Pose priority (first match wins). Interaction states outrank ambient ones so
/// a pet briefly overrides her resting face; `sleepy` outranks all because with
/// no BEE there is nothing to react to.
QueenPose resolveQueenPose({
  required bool connected,
  required bool sulking,
  required bool happy,
  required bool threatActive,
  required bool discovering,
}) {
  if (!connected) return QueenPose.sleepy;
  if (sulking) return QueenPose.angry;
  if (happy) return QueenPose.happy;
  if (threatActive) return QueenPose.thinking;
  if (discovering) return QueenPose.thinking;
  return QueenPose.neutral;
}

String queenPoseAsset(QueenPose pose) {
  switch (pose) {
    case QueenPose.sleepy:
      return 'assets/pose_sleepy_sleepy.png';
    case QueenPose.neutral:
      return 'assets/pose_neutral_neutral.png';
    case QueenPose.happy:
      return 'assets/pose_neutral_happy.png';
    case QueenPose.angry:
      return 'assets/pose_neutral_angry.png';
    case QueenPose.thinking:
      return 'assets/pose_think_think.png';
  }
}

String queenCaption(QueenPose pose, ThinkReason reason) {
  switch (pose) {
    case QueenPose.sleepy:
      return 'sleeping';
    case QueenPose.neutral:
      return 'all quiet';
    case QueenPose.happy:
      return "you're spoiling me ♥";
    case QueenPose.angry:
      return 'hey — quit it';
    case QueenPose.thinking:
      switch (reason) {
        case ThinkReason.threat:
          return 'threat on the network';
        case ThinkReason.discoveryNetwork:
          return 'new network spotted';
        case ThinkReason.discoveryDevice:
          return 'new device spotted';
        case ThinkReason.none:
          return 'something caught her eye';
      }
  }
}

/// Holds the time-based mood state and derives the current pose. Feed it pet
/// taps ([pet]) and observation snapshots ([observe]); read [stateAt] each
/// frame. `now` is injected so behaviour is deterministic in tests.
class QueenMoodTracker {
  // Tunable feel — retune by testing on-device.
  static const Duration kHappyHold = Duration(seconds: 4);
  static const Duration kAngryHold = Duration(seconds: 5);
  static const Duration kPetBurstWindow = Duration(seconds: 5);
  static const int kPetBurstCount = 5; // the (count+1)th pet in the window sulks her
  static const Duration kThreatHold = Duration(seconds: 4);
  static const Duration kDiscoveryBlip = Duration(seconds: 3);

  final List<DateTime> _petTimes = [];
  DateTime? _happyUntil;
  DateTime? _angryUntil;
  DateTime? _threatUntil;
  DateTime? _discoveryNetworkUntil;
  DateTime? _discoveryDeviceUntil;

  Set<String> _knownKeys = const {};
  bool _seeded = false;
  int? _lastAnomalySig;

  /// Record a pet tap. Returns what it did (ignored while sulking).
  PetResult pet(DateTime now) {
    if (_angryUntil != null && now.isBefore(_angryUntil!)) {
      return PetResult.ignored; // sulking — pets don't land
    }
    _petTimes.removeWhere((t) => now.difference(t) > kPetBurstWindow);
    _petTimes.add(now);
    if (_petTimes.length > kPetBurstCount) {
      _angryUntil = now.add(kAngryHold);
      _happyUntil = null;
      _petTimes.clear();
      return PetResult.angered;
    }
    _happyUntil = now.add(kHappyHold);
    return PetResult.happy;
  }

  /// Feed the current observation state each `bee` update.
  ///
  /// [obsKeys] is the set of observation ids (`"kind:mac"`); a key not seen
  /// before triggers a discovery blip. [classify] maps a newly-seen key to a
  /// [DiscoveryKind] so the caption can say "network" vs "device"; a key it
  /// maps to `null` (or when [classify] is omitted) doesn't blip. When both a
  /// network and a device appear at once, the network blip wins the caption.
  /// [anomalySignature] is any value that changes when an anomaly (threat)
  /// arrives or intensifies; a change holds the thinking pose for [kThreatHold]
  /// past the last change. Everything is seeded on the first call so
  /// pre-existing state doesn't fire on connect.
  void observe({
    required Set<String> obsKeys,
    required int anomalySignature,
    required DateTime now,
    DiscoveryKind? Function(String key)? classify,
  }) {
    if (!_seeded) {
      _knownKeys = Set.of(obsKeys);
      _lastAnomalySig = anomalySignature;
      _seeded = true;
      return;
    }
    for (final k in obsKeys) {
      if (_knownKeys.contains(k)) continue;
      switch (classify?.call(k)) {
        case DiscoveryKind.network:
          _discoveryNetworkUntil = now.add(kDiscoveryBlip);
          break;
        case DiscoveryKind.device:
          _discoveryDeviceUntil = now.add(kDiscoveryBlip);
          break;
        case null:
          break; // not a recon find we caption
      }
    }
    _knownKeys = Set.of(obsKeys);
    if (anomalySignature != _lastAnomalySig) {
      _threatUntil = now.add(kThreatHold);
      _lastAnomalySig = anomalySignature;
    }
  }

  ThinkReason _thinkReason(DateTime now) {
    if (_threatUntil != null && now.isBefore(_threatUntil!)) {
      return ThinkReason.threat;
    }
    if (_discoveryNetworkUntil != null &&
        now.isBefore(_discoveryNetworkUntil!)) {
      return ThinkReason.discoveryNetwork;
    }
    if (_discoveryDeviceUntil != null &&
        now.isBefore(_discoveryDeviceUntil!)) {
      return ThinkReason.discoveryDevice;
    }
    return ThinkReason.none;
  }

  /// The current pose + why-she's-thinking, at [now].
  ({QueenPose pose, ThinkReason reason}) stateAt(DateTime now,
      {required bool connected}) {
    if (!connected) return (pose: QueenPose.sleepy, reason: ThinkReason.none);
    final sulking = _angryUntil != null && now.isBefore(_angryUntil!);
    final happy = _happyUntil != null && now.isBefore(_happyUntil!);
    final reason = _thinkReason(now);
    final pose = resolveQueenPose(
      connected: connected,
      sulking: sulking,
      happy: happy,
      threatActive: reason == ThinkReason.threat,
      discovering: reason == ThinkReason.discoveryNetwork ||
          reason == ThinkReason.discoveryDevice,
    );
    return (pose: pose, reason: reason);
  }
}
