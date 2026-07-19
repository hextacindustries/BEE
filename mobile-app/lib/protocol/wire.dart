// Command & config wire vocabulary — MIRRORS firmware/src/core/evt.h (command_op_t,
// deauth_cmd_t) and firmware/src/core/config.h (config_key_t). AUTHORITATIVE on the
// firmware side. All multi-byte fields are little-endian.
//
// These builders produce the exact bytes ble_bridge's CmdCb/CfgCb expect. See the
// command table in firmware/README.md.
import 'dart:typed_data';

/// Control ops written to BeeGatt.chrCommand (command_op_t in evt.h).
enum BeeCommand {
  vpetInteract(0x0010),
  deauthFire(0x0020),
  netscanStart(0x0030),
  netscanStop(0x0031),
  badusbRun(0x0040),
  badusbStop(0x0041);

  const BeeCommand(this.op);
  final int op;
}

/// Config keys written to BeeGatt.chrConfig (config_key_t in config.h). The numeric
/// value is what rides the wire — keep aligned with the enum ORDER in config.h.
enum BeeConfigKey {
  homeChannel(1),
  powerMode(2),
  scanIntensity(3),
  deauthTestMode(4), // gated: ble_bridge REFUSES this over BLE
  usbMode(5), //         gated
  maxRelayDepth(6),
  vpetStats(7),
  csiEnabled(8),
  pcapEnabled(9),
  pcapChannel(10),
  netscanEnabled(11),
  netscanOpenOnly(12),
  badusbArmed(13); //    gated

  const BeeConfigKey(this.key);
  final int key;

  /// The three weapon/ethics gates the firmware refuses to set over BLE (they must be
  /// armed by a physically-present operator). The app should not offer these as BLE
  /// writes — the write would be silently dropped by ble_bridge's cfg_key_is_gated().
  bool get isGatedOverBle =>
      this == deauthTestMode || this == usbMode || this == badusbArmed;
}

/// Build the Command-characteristic payload for a simple op with optional i32 operands.
/// Layout {op:u16, a:i32, b:i32} — a/b omitted when null (firmware reads them only if
/// present). Do NOT use this for deauthFire — use [buildDeauthFire].
Uint8List buildCommand(BeeCommand cmd, {int? a, int? b}) {
  final bd = BytesBuilder();
  final head = ByteData(2)..setUint16(0, cmd.op, Endian.little);
  bd.add(head.buffer.asUint8List());
  if (a != null) {
    final d = ByteData(4)..setInt32(0, a, Endian.little);
    bd.add(d.buffer.asUint8List());
  }
  if (b != null) {
    // b alone is meaningless without a; the firmware only reads b when >=10 bytes.
    final d = ByteData(4)..setInt32(0, b, Endian.little);
    bd.add(d.buffer.asUint8List());
  }
  return bd.toBytes();
}

/// Build the 16-byte deauth order. MUST match deauth_cmd_t byte-for-byte:
/// op(u16) bssid[6] client[6] channel(u8) count(u8). [bssid]/[client] are 6 bytes each;
/// client FF:FF:FF:FF:FF:FF = broadcast deauth.
Uint8List buildDeauthFire({
  required List<int> bssid,
  required List<int> client,
  required int channel,
  required int count,
}) {
  assert(bssid.length == 6 && client.length == 6);
  final b = Uint8List(16);
  final bd = ByteData.view(b.buffer);
  bd.setUint16(0, BeeCommand.deauthFire.op, Endian.little);
  b.setRange(2, 8, bssid);
  b.setRange(8, 14, client);
  b[14] = channel & 0xFF;
  b[15] = count & 0xFF;
  return b;
}

/// Build the Config-characteristic payload {key:u16, value:i32} (6 bytes).
Uint8List buildConfig(BeeConfigKey key, int value) {
  final b = Uint8List(6);
  final bd = ByteData.view(b.buffer);
  bd.setUint16(0, key.key, Endian.little);
  bd.setInt32(2, value, Endian.little);
  return b;
}
