// The decoded scan record — Dart mirror of bee_observation_t (firmware/src/core/evt.h),
// carrying only the fields the wire TLVs actually convey (provenance rides the chunk/
// gossip header, not the record). Produced by protocol/tlv.dart.
import 'dart:typed_data';

/// obs_kind_t (evt.h). Values must match the firmware enum ordering.
enum ObsKind { wifiAp, wifiSta, bleDev, port, csiEvent, anomaly }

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
  final int rssi; // signed dBm; 0 for records that carry no RSSI (port/anom)
  final int channel;
  final int flags;

  // kind-specific
  final String? ssid; // wifiAp
  final int? port; // port
  final int? proto; // port
  final int? appearance; // bleDev
  final int? dopplerCq; // csiEvent (signed)

  const Observation({
    required this.kind,
    required this.mac,
    this.rssi = 0,
    this.channel = 0,
    this.flags = 0,
    this.ssid,
    this.port,
    this.proto,
    this.appearance,
    this.dopplerCq,
  });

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
        return 'ANOM $macString flags=0x${flags.toRadixString(16)}';
    }
  }
}

/// VPet mood/stats — mirror of vpet_evt_t (evt.h), carried as a TLV_MOOD record.
enum VpetMood { dormant, calm, curious, alert, agitated, fierce }

class VpetState {
  final VpetMood mood;
  final int alertness; // 0..100
  final int threat;
  final int courage;
  final int resonance;
  final bool stasis; // amber/dormant

  const VpetState({
    required this.mood,
    required this.alertness,
    required this.threat,
    required this.courage,
    required this.resonance,
    required this.stasis,
  });
}
