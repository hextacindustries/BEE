// The decoded scan record — Dart mirror of bee_observation_t (firmware/src/core/evt.h),
// carrying only the fields the wire TLVs actually convey (provenance rides the chunk/
// gossip header, not the record). Produced by protocol/tlv.dart.
import 'dart:typed_data';

/// obs_kind_t (evt.h). Values must match the firmware enum ordering.
enum ObsKind { wifiAp, wifiSta, bleDev, port, csiEvent, anomaly, shadow }

/// anom_subtype_t (evt.h) — what kind of anomaly a sensing module flagged. deauth/disassoc are
/// wifi_enum's flood detector; pwnagotchi/pineapple/multiSsid are its rogue-AP sniffers; the
/// bleXxx values are ble_scan's tracker/rogue-device sniffers. Ordering must match the firmware.
enum AnomSubtype {
  deauth,
  disassoc,
  pwnagotchi,
  pineapple,
  multiSsid,
  bleAirtag,
  bleFlipper,
  bleSkimmer,
  bleFlock,
}

/// persist_tier_t (firmware mod/persist/persist_classify.h) — how trustworthy a device's
/// identifier is for persistence. RANDOMIZED never raises a headline (honesty guard).
enum PersistTier { randomized, stable, tracker }

/// Coarse security flags packed into a WiFi AP record (OBSF_* in evt.h). Only the low
/// byte survives the TLV_AP encoding (tlv.cpp writes flags & 0xFF).
class ObsFlags {
  ObsFlags._();
  static const hidden = 1 << 0;
  static const encrypted = 1 << 1; // WEP/WPA/WPA2/WPA3 present (coarse)
  static const rogueSuspect = 1 << 2;
}

class Observation {
  final ObsKind kind;
  final Uint8List mac; // 6 bytes (AP/STA/BLE addr, or target host for port)
  final int rssi; // signed dBm; 0 for records with no RSSI (port; legacy 8-byte anom)
  final int channel;
  final int flags; // anomaly: flood intensity (frames counted in the window)

  // Provenance: which BEE sensed this. 0 = the connected BEE (local); non-zero = a swarm
  // peer, attributed by a TLV_ORIGIN marker in the ScanStream (see protocol/tlv.dart).
  final int originId;

  // kind-specific
  final String? ssid; // wifiAp
  final int? port; // port
  final int? proto; // port
  final int? appearance; // bleDev
  final int? dopplerCq; // csiEvent (signed)
  final int? anomSubtype; // anomaly (AnomSubtype index); null on legacy 8-byte records
  final int? anomSources; // anomaly: distinct spoofed transmitter MACs seen in the window
  final int? shadowTier;      // shadow (PersistTier index)
  final int? shadowWindows;   // shadow: 5-min windows the device was present in
  final int? shadowLocations; // shadow: distinct locations it was seen at
  final int? shadowScore;     // shadow: 0..255 persistence score
  final int? shadowFirstMs;   // shadow: device's first-seen timestamp (firmware ms)

  final int ageSeconds; // seconds since last seen (0 when absent/live)
  final bool active;    // firmware presence verdict (true when absent)
  final String? name;   // bleDev advertised name (null/empty when none)

  const Observation({
    required this.kind,
    required this.mac,
    this.rssi = 0,
    this.channel = 0,
    this.flags = 0,
    this.originId = 0,
    this.ssid,
    this.port,
    this.proto,
    this.appearance,
    this.dopplerCq,
    this.anomSubtype,
    this.anomSources,
    this.shadowTier,
    this.shadowWindows,
    this.shadowLocations,
    this.shadowScore,
    this.shadowFirstMs,
    this.ageSeconds = 0,
    this.active = true,
    this.name,
  });

  bool get isPeer => originId != 0;

  // ---- anomaly fingerprint (OBS_ANOMALY) ------------------------------------
  /// Flood intensity: deauth/disassoc frames counted in the detection window.
  int get anomIntensity => flags;

  /// deauth vs disassoc, when the record carries the extended fingerprint.
  AnomSubtype? get anomKind => anomSubtype == null
      ? null
      : AnomSubtype.values[anomSubtype!.clamp(0, AnomSubtype.values.length - 1)];

  /// True when the spoofed transmitter is the all-zero / broadcast address a flooder
  /// sprays instead of a real BSSID — one signal that the source MAC isn't a real identity.
  bool get _macIsSpoofPlaceholder =>
      mac.every((b) => b == 0x00) || mac.every((b) => b == 0xFF);

  /// True for the deauth/disassoc flood detector; false for the rogue-device sniffers
  /// (pwnagotchi/pineapple/multi-SSID), which carry no flood intensity or spoofed-source set.
  bool get anomIsFlood {
    final k = anomKind;
    return k == null || k == AnomSubtype.deauth || k == AnomSubtype.disassoc;
  }

  /// Coarse attack shape from the distinct-source count: a single real source reads as a
  /// targeted attack; many (or broadcast placeholders) as a band-wide carpet spoof.
  /// Only meaningful for floods.
  String get anomClass {
    final n = anomSources;
    if (n == null) return 'flood';
    if (n <= 1 && !_macIsSpoofPlaceholder) return 'targeted';
    return 'broadcast';
  }

  /// True for the BLE tracker/rogue-device sniffers (vs the WiFi anomalies).
  bool get anomIsBle {
    switch (anomKind) {
      case AnomSubtype.bleAirtag:
      case AnomSubtype.bleFlipper:
      case AnomSubtype.bleSkimmer:
      case AnomSubtype.bleFlock:
        return true;
      default:
        return false;
    }
  }

  /// Rogue APs (Pineapple / KARMA), band-wide carpet floods, and the fraud/surveillance BLE
  /// hits (skimmer / Flock) read hot (red); other gear (pwnagotchi, Flipper) and single
  /// targeted sources are cooler/informational (orange). AirTag is a privacy warning (orange).
  bool get anomIsHot {
    switch (anomKind) {
      case AnomSubtype.pineapple:
      case AnomSubtype.multiSsid:
      case AnomSubtype.bleSkimmer:
      case AnomSubtype.bleFlock:
        return true;
      case AnomSubtype.pwnagotchi:
      case AnomSubtype.bleAirtag:
      case AnomSubtype.bleFlipper:
        return false;
      default:
        return anomClass == 'broadcast';
    }
  }

  /// Headline for the alerts UI.
  String get anomHeadline {
    switch (anomKind) {
      case null:
        return 'FLOOD';
      case AnomSubtype.deauth:
        return 'DEAUTH FLOOD';
      case AnomSubtype.disassoc:
        return 'DISASSOC FLOOD';
      case AnomSubtype.pwnagotchi:
        return 'PWNAGOTCHI';
      case AnomSubtype.pineapple:
        return 'PINEAPPLE?';
      case AnomSubtype.multiSsid:
        return 'MULTI-SSID / KARMA';
      case AnomSubtype.bleAirtag:
        return 'FIND MY DEVICE'; // ambient presence, not a tracker threat — see anomBadge
      case AnomSubtype.bleFlipper:
        return 'FLIPPER ZERO';
      case AnomSubtype.bleSkimmer:
        // Deliberately hedged: the matcher fires on the stock names of cheap Bluetooth serial
        // modules (HC-05/06/08, HMSoft, BT05, JDY-08…). Those are the parts skimmers use, but
        // also the factory default on countless hobby modules — so this is a *possible* skimmer
        // module, not a confirmed skimmer. (Real classic HC-05 skimmers are BR/EDR and invisible
        // to a BLE scanner anyway; see firmware ble_scan + tools/bee_classic_beacon.)
        return 'SKIMMER MODULE?';
      case AnomSubtype.bleFlock:
        return 'FLOCK CAMERA';
    }
  }

  /// Short qualifier badge next to the headline. Floods → targeted/broadcast; sniffers → the
  /// nature of the hit (an honest reminder that the Pineapple OUI match is only a hint).
  String get anomBadge {
    switch (anomKind) {
      case AnomSubtype.pwnagotchi:
        return 'beacon';
      case AnomSubtype.pineapple:
        return 'oui hint';
      case AnomSubtype.multiSsid:
        return '$anomIntensity ssids';
      case AnomSubtype.bleAirtag:
        return 'nearby';
      case AnomSubtype.bleFlipper:
        return 'ble gear';
      case AnomSubtype.bleSkimmer:
        return 'ble skimmer';
      case AnomSubtype.bleFlock:
        return 'surveillance';
      default:
        return anomClass;
    }
  }

  /// Human label for compact one-liners (feed), e.g. "DEAUTH FLOOD · broadcast".
  String get anomLabel => '$anomHeadline · $anomBadge';

  bool get isShadow => kind == ObsKind.shadow;

  /// An unknown/corrupt tier byte degrades to `randomized` — the no-headline tier — rather than
  /// clamping up to `tracker`. Garbage off the wire (or a future tier this build doesn't know)
  /// must never be able to manufacture a "TRACKER SHADOWING YOU" alarm.
  PersistTier? get tier {
    final t = shadowTier;
    if (t == null) return null;
    return (t >= 0 && t < PersistTier.values.length)
        ? PersistTier.values[t]
        : PersistTier.randomized;
  }

  /// Headline for the SHADOW tab. Deliberately hedged — this reports persistence, not proof.
  String get shadowHeadline {
    switch (tier) {
      case PersistTier.tracker:   return 'TRACKER SHADOWING YOU';
      case PersistTier.stable:    return 'DEVICE SHADOWING YOU';
      case PersistTier.randomized:
      case null:                  return 'AMBIENT DEVICE';
    }
  }

  String get tierBadge {
    switch (tier) {
      case PersistTier.tracker:   return 'tracker';
      case PersistTier.stable:    return 'stable id';
      case PersistTier.randomized:
      case null:                  return 'randomized';
    }
  }

  /// Only stable-identifier and tracker hits are trustworthy enough to alarm on.
  bool get shadowIsHeadline =>
      isShadow && (tier == PersistTier.stable || tier == PersistTier.tracker);

  bool get isEncrypted => (flags & ObsFlags.encrypted) != 0;
  bool get isHidden => (flags & ObsFlags.hidden) != 0;
  bool get isRogueSuspect => (flags & ObsFlags.rogueSuspect) != 0;

  String get macString => mac
      .map((b) => b.toRadixString(16).padLeft(2, '0'))
      .join(':')
      .toUpperCase();

  @override
  String toString() {
    switch (kind) {
      case ObsKind.wifiAp:
        return 'AP $macString "${ssid ?? ''}" ch$channel ${rssi}dBm'
            '${isEncrypted ? ' 🔒' : ''}';
      case ObsKind.wifiSta:
        return 'STA $macString ch$channel ${rssi}dBm';
      case ObsKind.bleDev:
        return 'BLE $macString appearance=$appearance ${rssi}dBm';
      case ObsKind.port:
        return 'PORT $macString :$port/${proto == 6 ? 'tcp' : 'udp'}';
      case ObsKind.csiEvent:
        return 'CSI $macString dq=$dopplerCq';
      case ObsKind.anomaly:
        return 'ANOM $anomLabel ch$channel ${rssi}dBm x$anomIntensity'
            '${anomSources != null ? ' ($anomSources src)' : ''}';
      case ObsKind.shadow:
        return 'SHADOW $macString $shadowHeadline score=$shadowScore';
    }
  }
}

/// A phone-local "pinned" observation: survives Clear History regardless of kind. Persisted
/// to shared_preferences by BleService (recon_pins_v1), not part of the wire protocol.
class PinnedObs {
  final String key;
  final int kindIndex;
  final String label;
  final int rssi;
  final int pinnedAtMs;
  final int lastSeenAtMs;
  PinnedObs(this.key, this.kindIndex, this.label, this.rssi, this.pinnedAtMs, this.lastSeenAtMs);
  Map<String, dynamic> toJson() =>
      {'k': key, 'ki': kindIndex, 'l': label, 'r': rssi, 'p': pinnedAtMs, 's': lastSeenAtMs};
  static PinnedObs fromJson(Map<String, dynamic> j) =>
      PinnedObs(j['k'], j['ki'], j['l'], j['r'], j['p'], j['s']);
}

/// VPet mood/stats — mirror of vpet_evt_t (evt.h), carried as a TLV_MOOD record.
/// The 4 stats each map 1:1 to a real driver (firmware mod/vpet):
///   forage←discoveries · alertness←danger · bond←operator care · resonance←swarm proximity.
enum VpetMood { dormant, calm, curious, alert, agitated, fierce }

class VpetState {
  final VpetMood mood;
  final int forage; // 0..100  ordinary discoveries
  final int alertness; // 0..100  danger (anomaly/CSI/rogue)
  final int bond; // 0..100  operator care (anti-farmed)
  final int resonance; // 0..100  swarm proximity + contagion
  final bool stasis; // amber/dormant

  // 0 = the connected BEE; non-zero = a swarm peer (attributed via TLV_ORIGIN).
  final int originId;

  const VpetState({
    required this.mood,
    required this.forage,
    required this.alertness,
    required this.bond,
    required this.resonance,
    required this.stasis,
    this.originId = 0,
  });

  bool get isPeer => originId != 0;

  static const zero = VpetState(
    mood: VpetMood.calm,
    forage: 0,
    alertness: 0,
    bond: 0,
    resonance: 0,
    stasis: false,
  );

  /// One-line honest "why": names the dominant stat driving the current mood, so the UI can
  /// explain the mood string instead of faking mood = avg(stats).
  String get why {
    if (stasis) return 'dormant — encased in amber, no activity';
    switch (mood) {
      case VpetMood.fierce:
      case VpetMood.agitated:
        return 'high alertness — danger nearby';
      case VpetMood.alert:
        return 'alertness rising — something noticed';
      case VpetMood.curious:
        return 'foraging — new signals discovered';
      case VpetMood.calm:
        return bond >= forage && bond >= alertness
            ? 'settled — well tended'
            : 'calm — quiet airwaves';
      case VpetMood.dormant:
        return 'dormant — encased in amber';
    }
  }
}
