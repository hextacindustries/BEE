// Command & config wire vocabulary — MIRRORS firmware/src/core/evt.h (command_op_t,
// deauth_cmd_t) and firmware/src/core/config.h (config_key_t). AUTHORITATIVE on the
// firmware side. All multi-byte fields are little-endian.
//
// These builders produce the exact bytes ble_bridge's CmdCb/CfgCb expect. See the
// command table in firmware/README.md.
import 'dart:convert';
import 'dart:typed_data';

/// Control ops written to BeeGatt.chrCommand (command_op_t in evt.h).
enum BeeCommand {
  vpetInteract(0x0010),
  deauthFire(0x0020),
  netscanStart(0x0030),
  netscanStop(0x0031),
  usbeeRun(0x0040),
  usbeeStop(0x0041);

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
  usbMode(5), //         modal USB selector (0=cdc console/PCAP, 1=hid Ducky); BLE-settable, reboots
  maxRelayDepth(6),
  vpetStats(7),
  csiEnabled(8),
  pcapEnabled(9),
  pcapChannel(10),
  netscanEnabled(11),
  netscanOpenOnly(12),
  usbeeArmed(13), //    gated
  beaconMs(14); //       Stealth Mode beacon cadence (ms); 0 = Dark. NOT gated (benign).

  const BeeConfigKey(this.key);
  final int key;

  /// The firing gates the firmware refuses to set over BLE (they must be armed by a
  /// physically-present operator). The app should not offer these as BLE writes — the write
  /// would be silently dropped by ble_bridge's cfg_key_is_gated(). usbMode is NOT here: it's
  /// a modal port selector (PCAP vs Ducky), not a trigger, so the app drives it directly.
  bool get isGatedOverBle =>
      this == deauthTestMode || this == usbeeArmed;
}

/// Stealth Mode beacon-cadence presets — mirror the CFG_BEACON_MS values in config.h.
/// Governs how often this BEE beacons its presence/mood to the swarm. Dark (0) = mesh-silent:
/// the BEE still listens and its own phone view keeps updating, but it originates no beacon.
enum StealthPreset {
  lively('Lively', 5000, 'Beacons every ~5s — loudest, snappiest swarm presence'),
  normal('Normal', 15000, 'Beacons every ~15s — the default balance'),
  stealth('Stealth', 60000, 'Beacons every ~60s — quiet, low RF noise'),
  dark('Dark', 0, 'Silent — originates no beacon (still listens & relays)');

  const StealthPreset(this.label, this.ms, this.blurb);
  final String label;
  final int ms;
  final String blurb;

  /// Closest preset for a raw ms value read back from the BEE (exact match, else nearest).
  static StealthPreset fromMs(int ms) {
    if (ms == 0) return StealthPreset.dark;
    var best = StealthPreset.normal;
    var bestDiff = 1 << 30;
    for (final p in StealthPreset.values) {
      if (p.ms == 0) continue;
      final d = (p.ms - ms).abs();
      if (d < bestDiff) {
        bestDiff = d;
        best = p;
      }
    }
    return best;
  }
}

/// Netscan scan presets — carried in the CMD_NETSCAN_START `a` operand (command_evt_t.a).
/// MIRRORS the encoding netscan.cpp reads: 0 = full common-port scan, -1 = host discovery
/// (ping), >0 = single TCP-port sweep of that port. Firmware is authoritative. On older
/// firmware that ignores `a`, any preset harmlessly degrades to the full scan.
enum ScanPreset {
  full('Full scan', 0, 'Common ports on the gateway + every live host on the /24'),
  ping('Ping sweep', -1, 'Host discovery — which devices are up (TCP-based)'),
  arp('ARP sweep', -2, 'Layer-2 host discovery — catches silent hosts the ping misses'),
  http('HTTP', 80, 'Web servers — TCP 80 across the subnet'),
  https('HTTPS', 443, 'TLS web servers — TCP 443'),
  ssh('SSH', 22, 'Remote shells — TCP 22'),
  rdp('RDP', 3389, 'Windows remote desktop — TCP 3389'),
  smb('SMB', 445, 'Windows file sharing — TCP 445'),
  telnet('Telnet', 23, 'Legacy remote shells — TCP 23'),
  smtp('SMTP', 25, 'Mail servers — TCP 25'),
  dns('DNS', 53, 'Resolvers (TCP 53 — zone-transfer capable)');

  const ScanPreset(this.label, this.arg, this.blurb);
  final String label;
  final int arg; // the command_evt_t.a value the firmware reads
  final String blurb;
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

/// Build the NetscanTarget payload for BeeGatt.chrNetscanTarget:
/// {ssid_len:u8, ssid, pass_len:u8, pass}. SSID 1..32, passphrase 0..63 (empty = OPEN).
/// An empty return (ssid blank) clears the target on the firmware side. UTF-8 encoded.
Uint8List buildNetscanTarget(String ssid, String pass) {
  final s = utf8.encode(ssid.trim());
  final p = utf8.encode(pass);
  if (s.isEmpty || s.length > 32 || p.length > 63) return Uint8List(0);
  final b = BytesBuilder();
  b.addByte(s.length);
  b.add(s);
  b.addByte(p.length);
  b.add(p);
  return b.toBytes();
}

// ---- NetscanStatus (BEE → phone) -------------------------------------------
// MIRRORS firmware/src/core/evt.h (netscan_state_t / netscan_reason_t) and the
// serialization in ble_bridge.cpp notify_netscan_status(). Decode-only: the BEE
// pushes this on BeeGatt.chrNetscanStatus at each transition of a netscan run.

/// Run phase. Order MUST match netscan_state_t in evt.h.
enum NetscanState { idle, connecting, scanning, done, failed }

/// Why a run ended (meaningful on done/failed). Order MUST match netscan_reason_t.
enum NetscanReason { none, noTarget, noLease, noSta, join, aborted, disabled }

class NetscanStatus {
  final NetscanState state;
  final NetscanReason reason;
  final int hosts; // live hosts port-scanned this run
  final int ports; // open ports found this run
  final String ip; // "a.b.c.d" (0.0.0.0 before DHCP)
  final String ssid; // target network ('' when unknown, e.g. no-target failure)

  const NetscanStatus({
    required this.state,
    required this.reason,
    required this.hosts,
    required this.ports,
    required this.ip,
    required this.ssid,
  });

  bool get inProgress =>
      state == NetscanState.connecting || state == NetscanState.scanning;
  bool get hasIp => ip.isNotEmpty && ip != '0.0.0.0';
}

/// Decode a NetscanStatus notification. Returns null on a runt frame (<11 bytes).
NetscanStatus? parseNetscanStatus(Uint8List b) {
  if (b.length < 11) return null;
  NetscanState st(int i) =>
      i < NetscanState.values.length ? NetscanState.values[i] : NetscanState.idle;
  NetscanReason rs(int i) =>
      i < NetscanReason.values.length ? NetscanReason.values[i] : NetscanReason.none;
  final slen = b[10];
  final ssid = (11 + slen <= b.length)
      ? utf8.decode(b.sublist(11, 11 + slen), allowMalformed: true)
      : '';
  return NetscanStatus(
    state: st(b[0]),
    reason: rs(b[1]),
    hosts: b[2] | (b[3] << 8),
    ports: b[4] | (b[5] << 8),
    ip: '${b[6]}.${b[7]}.${b[8]}.${b[9]}',
    ssid: ssid,
  );
}

/// Build the Config-characteristic payload {key:u16, value:i32} (6 bytes).
Uint8List buildConfig(BeeConfigKey key, int value) {
  final b = Uint8List(6);
  final bd = ByteData.view(b.buffer);
  bd.setUint16(0, key.key, Endian.little);
  bd.setInt32(2, value, Endian.little);
  return b;
}
