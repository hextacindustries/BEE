// TLV decoder — the inverse of firmware/src/proto/tlv.cpp (tlv_decode_obs / _vpet).
// A record is type(1) len(1) value(len); values little-endian. THAT FILE IS
// AUTHORITATIVE — this must decode it byte-for-byte.
import 'dart:convert';
import 'dart:typed_data';
import '../models/observation.dart';

/// tlv_type_t (tlv.h).
class TlvType {
  TlvType._();
  static const ap = 0x01;
  static const sta = 0x02;
  static const ble = 0x03;
  static const port = 0x04;
  static const csi = 0x05;
  static const anom = 0x06;
  static const shadow = 0x07; // mac[6] rssi(i8) tier windows locations score first_ms(u32)
  static const mood = 0x10;
  static const stat = 0x11; // reserved
  static const origin = 0x20; // origin_id(u16) attribution marker (ble_bridge scan stream)
  static const name = 0x21; // node_id(u16) name_len(u8) name[..≤20] — swarm operator name
}

/// A decoded TLV_NAME record: a swarm peer's (or this BEE's) operator name.
class TlvName {
  final int nodeId;
  final String name;
  const TlvName(this.nodeId, this.name);
}

/// Result of decoding one record: how many bytes were consumed, and whichever payload
/// (if any) it produced. `consumed == 0` means truncated/garbage → stop the parse.
class TlvRecord {
  final int consumed;
  final Observation? obs;
  final VpetState? vpet;
  final int? originMarker; // set by a TLV_ORIGIN record: switch the walker's current origin
  final TlvName? name; // set by a TLV_NAME record: a swarm peer's operator name
  const TlvRecord(this.consumed, {this.obs, this.vpet, this.originMarker, this.name});
  static const stop = TlvRecord(0);
}

int _u16(Uint8List b, int o) => b[o] | (b[o + 1] << 8);
int _i16(Uint8List b, int o) {
  final v = _u16(b, o);
  return v >= 0x8000 ? v - 0x10000 : v;
}

int _i8(int v) => v >= 0x80 ? v - 0x100 : v;

/// Decode one TLV record at [buf] offset [off]. Mirrors tlv_decode_obs + tlv_decode_vpet:
/// unknown/short-but-framed records are consumed and skipped (obs/vpet null); truncated
/// records return [TlvRecord.stop]. [origin] is the current attribution (from the last
/// TLV_ORIGIN marker) stamped onto produced records; a TLV_ORIGIN record itself yields an
/// [TlvRecord.originMarker] the caller uses to update that current origin.
TlvRecord decodeTlv(Uint8List buf, int off, {int origin = 0}) {
  final avail = buf.length - off;
  if (avail < 2) return TlvRecord.stop;
  final type = buf[off];
  final len = buf[off + 1];
  if (2 + len > avail) return TlvRecord.stop; // truncated → stop
  final v = off + 2; // value start
  final total = 2 + len;

  Uint8List mac6() => Uint8List.sublistView(buf, v, v + 6);

  switch (type) {
    case TlvType.ap:
      if (len < 10) return TlvRecord(total); // malformed-but-framed → skip
      final rssi = _i8(buf[v + 6]);
      final channel = buf[v + 7];
      final flags = buf[v + 8];
      var sl = buf[v + 9];
      if (sl > 32) sl = 32;
      if (10 + sl > len) return TlvRecord(total);
      final ssid = String.fromCharCodes(buf, v + 10, v + 10 + sl);
      final hasAge = 10 + sl + 3 <= len;
      final ageBase = v + 10 + sl;
      final ageSeconds = hasAge ? (buf[ageBase] | (buf[ageBase + 1] << 8)) : 0;
      final active = hasAge ? buf[ageBase + 2] != 0 : true;
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.wifiAp,
            mac: mac6(),
            rssi: rssi,
            channel: channel,
            flags: flags,
            ssid: ssid,
            originId: origin,
            ageSeconds: ageSeconds,
            active: active,
          ));
    case TlvType.sta:
      if (len < 8) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.wifiSta,
            mac: mac6(),
            rssi: _i8(buf[v + 6]),
            channel: buf[v + 7],
            originId: origin,
          ));
    case TlvType.ble:
      if (len < 9) return TlvRecord(total);
      final rssi = _i8(buf[v + 6]);
      final appearance = _u16(buf, v + 7);
      var off2 = 9;
      String? name;
      if (off2 < len) {
        final nl = buf[v + off2];
        off2 += 1;
        if (off2 + nl <= len) {
          name = String.fromCharCodes(buf, v + off2, v + off2 + nl);
          off2 += nl;
        }
      }
      final hasAge = off2 + 3 <= len;
      final ageSeconds = hasAge ? (buf[v + off2] | (buf[v + off2 + 1] << 8)) : 0;
      final active = hasAge ? buf[v + off2 + 2] != 0 : true;
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.bleDev,
            mac: mac6(),
            rssi: rssi,
            appearance: appearance,
            name: (name?.isEmpty ?? true) ? null : name,
            ageSeconds: ageSeconds,
            active: active,
            originId: origin,
          ));
    case TlvType.port:
      if (len < 9) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.port,
            mac: mac6(),
            port: _u16(buf, v + 6),
            proto: buf[v + 8],
            originId: origin,
          ));
    case TlvType.csi:
      if (len < 8) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.csiEvent,
            mac: mac6(),
            dopplerCq: _i16(buf, v + 6),
            originId: origin,
          ));
    case TlvType.anom:
      // mac[6] flags(u16) [ch(u8) rssi(i8) subtype(u8) sources(u8)]. The trailing 4-byte
      // fingerprint is optional: legacy 8-byte records omit it (channel/rssi/subtype/sources
      // stay null/0), matching tlv.cpp's `if (len >= 12)` extension guard.
      if (len < 8) return TlvRecord(total);
      final extended = len >= 12;
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.anomaly,
            mac: mac6(),
            flags: _u16(buf, v + 6),
            channel: extended ? buf[v + 8] : 0,
            rssi: extended ? _i8(buf[v + 9]) : 0,
            anomSubtype: extended ? buf[v + 10] : null,
            anomSources: extended ? buf[v + 11] : null,
            originId: origin,
          ));
    case TlvType.shadow:
      if (len < 15) return TlvRecord(total); // malformed-but-framed → skip
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.shadow,
            mac: mac6(),
            rssi: _i8(buf[v + 6]),
            shadowTier: buf[v + 7],
            shadowWindows: buf[v + 8],
            shadowLocations: buf[v + 9],
            shadowScore: buf[v + 10],
            shadowFirstMs: buf[v + 11] |
                (buf[v + 12] << 8) |
                (buf[v + 13] << 16) |
                (buf[v + 14] << 24),
            originId: origin,
          ));
    case TlvType.mood:
      // Byte order (tlv.cpp tlv_encode_vpet): mood, forage, alertness, bond, resonance, stasis.
      if (len < 6) return TlvRecord(total);
      final moodByte = buf[v];
      final mood = moodByte < VpetMood.values.length
          ? VpetMood.values[moodByte]
          : VpetMood.dormant;
      return TlvRecord(total,
          vpet: VpetState(
            mood: mood,
            forage: buf[v + 1],
            alertness: buf[v + 2],
            bond: buf[v + 3],
            resonance: buf[v + 4],
            stasis: buf[v + 5] != 0,
            originId: origin,
          ));
    case TlvType.origin:
      if (len < 2) return TlvRecord(total);
      return TlvRecord(total, originMarker: _u16(buf, v));
    case TlvType.name:
      // node_id(u16) name_len(u8) name[name_len]. Mirrors tlv_decode_name: clamp to 20,
      // short-but-framed → skip cleanly (name null). Not attributed to a scan origin.
      if (len < 3) return TlvRecord(total);
      final node = _u16(buf, v);
      var nl = buf[v + 2];
      if (nl > 20) nl = 20;
      if (3 + nl > len) return TlvRecord(total);
      final nm = utf8.decode(
          Uint8List.sublistView(buf, v + 3, v + 3 + nl),
          allowMalformed: true);
      return TlvRecord(total, name: TlvName(node, nm));
    default:
      return TlvRecord(total); // stat/unknown → skip cleanly
  }
}

/// Decode every record in a TLV area (one ScanStream chunk's payload). Stops on the
/// first truncated record (mirrors the firmware's cursor-advance loop).
class TlvBatch {
  final List<Observation> observations;
  final List<VpetState> vpets;
  final List<TlvName> names;
  const TlvBatch(this.observations, this.vpets, this.names);
}

TlvBatch decodeTlvArea(Uint8List area) {
  final obs = <Observation>[];
  final vpets = <VpetState>[];
  final names = <TlvName>[];
  var off = 0;
  var origin = 0; // per-area default (0 = this BEE) until a TLV_ORIGIN marker changes it
  while (off < area.length) {
    final r = decodeTlv(area, off, origin: origin);
    if (r.consumed == 0) break; // truncated/garbage
    if (r.originMarker != null) origin = r.originMarker!;
    if (r.obs != null) obs.add(r.obs!);
    if (r.vpet != null) vpets.add(r.vpet!);
    if (r.name != null) names.add(r.name!);
    off += r.consumed;
  }
  return TlvBatch(obs, vpets, names);
}
