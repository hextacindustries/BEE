// GATT UUID contract — MIRRORS firmware/src/mod/ble_bridge/ble_uuids.h byte-for-byte.
// That header is AUTHORITATIVE (ARCHITECTURE §7). If a UUID changes there, change it
// here; protocol-guardian audits that these two stay in agreement.
//
// Base: xxxxxxxx-B33F-4BEE-8EE0-000000000000. Battery uses the SIG 16-bit 0x2A19.
library;

String _bee(String s16) => '$s16-B33F-4BEE-8EE0-000000000000';

class BeeGatt {
  BeeGatt._();

  // Control Service (§7.1)
  static final svcControl = _bee('BEE00001');
  static final chrCommand = _bee('BEE00101'); // write:  {op:u16, a:i32, b:i32}
  static final chrConfig = _bee('BEE00102'); //  r/w:    {key:u16, value:i32}
  static final chrStatus = _bee('BEE00103'); //  notify: {mode:u8, channel:u8}
  static final chrNetscanTarget =
      _bee('BEE00104'); //             write:  {ssid_len:u8, ssid, pass_len:u8, pass} (empty = clear)
  static final chrNetscanStatus =
      _bee('BEE00105'); //             notify: {state:u8, reason:u8, hosts:u16, ports:u16, ip[4], ssid_len:u8, ssid}

  // Scan Data Service (bulk path, §7.2)
  static final svcScanData = _bee('BEE00002');
  static final chrScanStream = _bee('BEE00201'); // notify: chunk frame (§7.2)
  static final chrScanCtrl = _bee('BEE00202'); //   write:  pagination/backpressure

  // Telemetry Service
  static final svcTelemetry = _bee('BEE00003');
  static final chrMetrics = _bee('BEE00302'); // notify: {uptime_s, free_heap, bus_drops} u32×3
  // Battery Level = SIG 0x2A19, expands to the full 128-bit base SIG UUID.
  static const chrBattery = '00002a19-0000-1000-8000-00805f9b34fb';

  // VPet Service
  static final svcVpet = _bee('BEE00004');
  static final chrVpetStats = _bee('BEE00401'); // notify/read: 6 bytes (mood + 4 stats + stasis)
  static final chrVpetInteract = _bee('BEE00402'); // write: any bytes = a pet

  // Messaging Service (directed 1:1 + QR pairing, MVP #8 — §5.4). The BEE owns the X25519
  // keypair; the phone is a terminal. See protocol/msg.dart for the char body layouts.
  static final svcMessaging = _bee('BEE00005');
  static final chrIdentity = _bee('BEE00501'); //  read:   {node_id:u16, pubkey[32]} — encode as QR
  static final chrAddFriend = _bee('BEE00502'); // write:  {node_id:u16, pubkey[32]} — pair a peer
  static final chrRemoveFriend = _bee('BEE00506'); // write: {node_id:u16} — unpair a peer
  static final chrSendMsg = _bee('BEE00503'); //   write:  {dest_id:u16, msg_id:u16, text(utf8 ≤160)}
  static final chrMsgStream = _bee('BEE00504'); // notify: {src_id:u16, msg_id:u16, len:u8, text} inbound
  static final chrMsgStatus = _bee('BEE00505'); // notify: {msg_id:u16, state:u8} delivery receipt (M6)

  // The firmware advertises "BEE-XXXXXX" (ble_bridge: adv->setName), where XXXXXX is
  // the last 3 bytes of the BT MAC. Match on this prefix, not an exact string.
  static const advertisedNamePrefix = 'BEE';
}

/// Per-unit BEE identity. The 6-hex code is stable hardware identity (last 3 MAC
/// bytes); a nickname is layered on top phone-side. Sourced from the advertised
/// name when present, else derived from the remoteId MAC (Android exposes it).
class BeeId {
  BeeId._();

  static final _fromName = RegExp(r'^BEE[-_ ]?([0-9A-Fa-f]{6})$', caseSensitive: false);

  /// "38A496" from adv name "BEE-38A496", else from a MAC like "DC:B4:D9:38:A4:96".
  static String code({String advName = '', String id = ''}) {
    final m = _fromName.firstMatch(advName.trim());
    if (m != null) return m.group(1)!.toUpperCase();
    final hex = id.replaceAll(RegExp('[:-]'), '');
    if (hex.length >= 6) return hex.substring(hex.length - 6).toUpperCase();
    return '??????';
  }

  /// Canonical label with no nickname, e.g. "BEE-38A496".
  static String label({String advName = '', String id = ''}) =>
      'BEE-${code(advName: advName, id: id)}';
}

// ScanStream chunk header flags (§7.2 byte 0) — mirrors ble_uuids.h.
class ChunkFlag {
  ChunkFlag._();
  static const first = 0x01;
  static const last = 0x02;
  static const more = 0x04; // continuous stream, total unknown
}
