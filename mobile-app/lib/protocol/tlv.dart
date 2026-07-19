// TLV decoder — the inverse of firmware/src/proto/tlv.cpp (tlv_decode_obs / _vpet).
// A record is type(1) len(1) value(len); values little-endian. THAT FILE IS
// AUTHORITATIVE — this must decode it byte-for-byte.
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
  static const mood = 0x10;
  static const stat = 0x11; // reserved
}

/// Result of decoding one record: how many bytes were consumed, and whichever payload
/// (if any) it produced. `consumed == 0` means truncated/garbage → stop the parse.
class TlvRecord {
  final int consumed;
  final Observation? obs;
  final VpetState? vpet;
  const TlvRecord(this.consumed, {this.obs, this.vpet});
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
/// records return [TlvRecord.stop].
TlvRecord decodeTlv(Uint8List buf, int off) {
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
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.wifiAp,
            mac: mac6(),
            rssi: rssi,
            channel: channel,
            flags: flags,
            ssid: ssid,
          ));
    case TlvType.sta:
      if (len < 8) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.wifiSta,
            mac: mac6(),
            rssi: _i8(buf[v + 6]),
            channel: buf[v + 7],
          ));
    case TlvType.ble:
      if (len < 9) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.bleDev,
            mac: mac6(),
            rssi: _i8(buf[v + 6]),
            appearance: _u16(buf, v + 7),
          ));
    case TlvType.port:
      if (len < 9) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.port,
            mac: mac6(),
            port: _u16(buf, v + 6),
            proto: buf[v + 8],
          ));
    case TlvType.csi:
      if (len < 8) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.csiEvent,
            mac: mac6(),
            dopplerCq: _i16(buf, v + 6),
          ));
    case TlvType.anom:
      if (len < 8) return TlvRecord(total);
      return TlvRecord(total,
          obs: Observation(
            kind: ObsKind.anomaly,
            mac: mac6(),
            flags: _u16(buf, v + 6),
          ));
    case TlvType.mood:
      if (len < 6) return TlvRecord(total);
      final moodByte = buf[v];
      final mood = moodByte < VpetMood.values.length
          ? VpetMood.values[moodByte]
          : VpetMood.dormant;
      return TlvRecord(total,
          vpet: VpetState(
            mood: mood,
            alertness: buf[v + 1],
            threat: buf[v + 2],
            courage: buf[v + 3],
            resonance: buf[v + 4],
            stasis: buf[v + 5] != 0,
          ));
    default:
      return TlvRecord(total); // stat/unknown → skip cleanly
  }
}

/// Decode every record in a TLV area (one ScanStream chunk's payload). Stops on the
/// first truncated record (mirrors the firmware's cursor-advance loop).
class TlvBatch {
  final List<Observation> observations;
  final List<VpetState> vpets;
  const TlvBatch(this.observations, this.vpets);
}

TlvBatch decodeTlvArea(Uint8List area) {
  final obs = <Observation>[];
  final vpets = <VpetState>[];
  var off = 0;
  while (off < area.length) {
    final r = decodeTlv(area, off);
    if (r.consumed == 0) break; // truncated/garbage
    if (r.obs != null) obs.add(r.obs!);
    if (r.vpet != null) vpets.add(r.vpet!);
    off += r.consumed;
  }
  return TlvBatch(obs, vpets);
}
