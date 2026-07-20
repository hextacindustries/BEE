// BleService — the Queen link. Scans for BEEs, connects, and bridges the GATT contract
// (protocol/gatt.dart) to app state: it subscribes to ScanStream/VPet/Metrics/Status
// notifications, decodes them via the protocol layer, and exposes command/config writes.
//
// A ChangeNotifier for now (ListenableBuilder in the UI); migrates cleanly to Riverpod
// when the app grows. All BLE plumbing lives here — screens never touch flutter_blue_plus.
import 'dart:async';
import 'package:flutter/foundation.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../protocol/gatt.dart';
import '../protocol/chunk.dart';
import '../protocol/wire.dart';
import '../models/observation.dart';

enum LinkState { idle, scanning, connecting, connected, disconnected }

/// A swarm member heard *through* the connected BEE's mesh, attributed by origin_id (the
/// low 16 bits of that BEE's MAC, carried in the gossip frame and surfaced to the phone via
/// TLV_ORIGIN markers). Not a BLE connection — this is the mesh view the Queen aggregates.
class PeerState {
  final int originId;
  VpetState? vpet; // latest attributed mood, if the peer has beaconed one
  DateTime lastSeen;
  int recordCount; // attributed records seen from this peer (this session)
  final Map<String, Observation> obs = {}; // attributed observations, keyed "kind:mac"

  PeerState(this.originId) : lastSeen = DateTime.now(), recordCount = 0;

  /// 4-hex mesh code shown in the UI (e.g. "A524").
  String get code => originId.toRadixString(16).padLeft(4, '0').toUpperCase();

  /// Seconds since we last heard this peer — drives dot decay in the UI.
  int get ageSeconds => DateTime.now().difference(lastSeen).inSeconds;
}

/// One entry in the Alerts dashboard log. Anomalies are deduped-by-MAC in the scan tables
/// (a flooder spoofing 00:00:… would collapse to a single row), so the alert *history* lives
/// in its own append-only, time-stamped, capped log instead — every flood the BEE flags,
/// local or peer, newest last.
class AlertEntry {
  final Observation obs; // the anomaly record (carries channel/rssi/subtype/sources/intensity)
  final DateTime at; // when the phone received it
  AlertEntry(this.obs) : at = DateTime.now();

  /// Origin label: this BEE (local) or the mesh code of the peer that saw it.
  bool get isPeer => obs.isPeer;
  String get sourceLabel =>
      isPeer ? 'BEE-${obs.originId.toRadixString(16).padLeft(4, '0').toUpperCase()}' : 'THIS BEE';
  int get ageSeconds => DateTime.now().difference(at).inSeconds;
}

/// A discovered-but-not-yet-connected BEE (or any advertiser we surface while scanning).
class ScannedBee {
  final BluetoothDevice device;
  final int rssi;
  final String advName; // advertised name captured at scan time ("BEE-XXXXXX")
  ScannedBee(this.device, this.rssi, {this.advName = ''});
  String get id => device.remoteId.str;
  /// Stable 6-hex hardware code (from the advertised name, else the MAC).
  String get code => BeeId.code(advName: advName, id: id);
}

class BleService extends ChangeNotifier {
  LinkState _link = LinkState.idle;
  LinkState get link => _link;

  final Map<String, ScannedBee> _found = {};
  List<ScannedBee> get found =>
      _found.values.toList()..sort((a, b) => b.rssi.compareTo(a.rssi));

  BluetoothDevice? _device;
  String _connectedAdvName = '';
  String? get connectedId => _device?.remoteId.str;

  // ---- phone-local nicknames ({remoteId -> name}) ---------------------------
  // Names live on this phone only. Cross-Queen/device-stored identity needs BLE
  // bonding+auth first (any phone can currently control any BEE) — a later feature.
  final Map<String, String> _nicknames = {};
  static const _nickPrefix = 'nick:';

  Future<void> loadNicknames() async {
    final prefs = await SharedPreferences.getInstance();
    for (final k in prefs.getKeys()) {
      if (k.startsWith(_nickPrefix)) {
        final v = prefs.getString(k);
        if (v != null && v.isNotEmpty) _nicknames[k.substring(_nickPrefix.length)] = v;
      }
    }
    notifyListeners();
  }

  String? nicknameFor(String id) => _nicknames[id];

  /// Display label: "Nickname (BEE-XXXXXX)" if named, else "BEE-XXXXXX".
  String labelFor(String id, {String advName = ''}) {
    final code = BeeId.code(advName: advName, id: id);
    final nick = _nicknames[id];
    return (nick != null && nick.isNotEmpty) ? '$nick (BEE-$code)' : 'BEE-$code';
  }

  Future<void> setNickname(String id, String? name) async {
    final prefs = await SharedPreferences.getInstance();
    final trimmed = name?.trim() ?? '';
    if (trimmed.isEmpty) {
      _nicknames.remove(id);
      await prefs.remove('$_nickPrefix$id');
    } else {
      _nicknames[id] = trimmed;
      await prefs.setString('$_nickPrefix$id', trimmed);
    }
    notifyListeners();
  }

  /// Label for the currently-connected BEE (uses the name we saw while scanning).
  String get connectedLabel =>
      _device == null ? '—' : labelFor(_device!.remoteId.str, advName: _connectedAdvName);

  // Live decoded state surfaced to the UI.
  final Map<String, Observation> _obs = {}; // this BEE's own scans, keyed "kind:mac"
  List<Observation> get observations => _obs.values.toList();

  // Append-only alert history for the Alerts dashboard (see AlertEntry). Capped ring so a
  // sustained flood can't grow it without bound; newest last.
  static const _alertCap = 250;
  final List<AlertEntry> _alerts = [];
  List<AlertEntry> get alerts => List.unmodifiable(_alerts);

  void _logAlert(Observation o) {
    _alerts.add(AlertEntry(o));
    if (_alerts.length > _alertCap) _alerts.removeRange(0, _alerts.length - _alertCap);
  }

  // Swarm members heard through the mesh, attributed by origin_id (TLV_ORIGIN).
  final Map<int, PeerState> _peers = {};
  List<PeerState> get peers =>
      _peers.values.toList()..sort((a, b) => a.lastSeen.compareTo(b.lastSeen) * -1);

  /// A swarm BEE we haven't heard from in this long is considered gone: it leaves the
  /// mesh count and stops rendering (HIVE + SWARM). Tuned to ~2 missed beacons at the
  /// Normal preset (15 s) so an unplugged BEE drops fast. NOTE: a live BEE on the
  /// Stealth preset (60 s cadence) will blink out between beacons — bump this if you
  /// run Stealth swarms.
  static const peerExpiry = Duration(seconds: 35);

  Timer? _peerReaper;
  BleService() {
    _peerReaper =
        Timer.periodic(const Duration(seconds: 3), (_) => _reapPeers());
  }

  /// Drop peers gone silent past [peerExpiry]. Runs on a timer because a BEE going
  /// away sends nothing — without this the count/scene would never refresh downward.
  void _reapPeers() {
    final before = _peers.length;
    _peers.removeWhere((_, p) => p.ageSeconds >= peerExpiry.inSeconds);
    if (_peers.length != before) notifyListeners();
  }

  /// This BEE's own vpet (origin 0) — the mood ring on the VPET screen. Peer moods live in
  /// [peers], never here, so the ring is always this connected BEE, honestly.
  VpetState? vpet;

  /// Current Stealth Mode cadence, as last set from the app (the BEE has no config-readback
  /// characteristic, so this reflects our intent, not a device echo). Null until first set.
  StealthPreset? beaconPreset;

  int? batteryPct;
  ({int uptimeS, int freeHeap, int busDrops})? metrics;
  ({int mode, int channel})? radioStatus;
  int chunkCrcErrors = 0;

  /// Weapon-arm state, read (never set) from the Status characteristic byte 2 (see _onStatus).
  /// The gates are physical-only — the phone shows whether the operator has armed the BEE with
  /// its BOOT button, it cannot arm from here. Null until the first Status notify.
  ({bool deauth, bool badusb})? weaponArm;
  bool get deauthArmed => weaponArm?.deauth ?? false;
  bool get badusbArmed => weaponArm?.badusb ?? false;
  /// True once the connected firmware is new enough to report arm state (3-byte Status frame).
  bool get reportsArmState => weaponArm != null;

  /// Latest netscan run state/outcome pushed by the BEE (null until the first run,
  /// or after [clearNetscanStatus]). Drives the scan-progress banner in the UI.
  NetscanStatus? netscanStatus;
  void clearNetscanStatus() {
    netscanStatus = null;
    notifyListeners();
  }

  final List<StreamSubscription> _subs = [];
  StreamSubscription<List<ScanResult>>? _scanSub;
  StreamSubscription<BluetoothConnectionState>? _connSub;

  // ---- scanning -------------------------------------------------------------
  Future<void> startScan({Duration timeout = const Duration(seconds: 10)}) async {
    if (await FlutterBluePlus.isSupported == false) return;
    // Nudge the adapter on where needed; on iOS this is a no-op.
    _found.clear();
    _setLink(LinkState.scanning);

    _scanSub?.cancel();
    _scanSub = FlutterBluePlus.scanResults.listen((results) {
      for (final r in results) {
        // Names can arrive with stray whitespace / null padding, and platformName is
        // often empty pre-connect — normalize before comparing. Every BEE now
        // advertises "BEE-XXXXXX", so match the "BEE" prefix, not an exact string.
        final name = r.device.platformName.trim();
        final advName = r.advertisementData.advName.trim();
        final prefix = BeeGatt.advertisedNamePrefix.toLowerCase();
        // Also surface anything advertising our Control service UUID (covers platforms
        // that hide the name pre-connect).
        final advertisesControl = r.advertisementData.serviceUuids
            .any((g) => g.str128.toLowerCase() == BeeGatt.svcControl.toLowerCase());
        if (name.toLowerCase().startsWith(prefix) ||
            advName.toLowerCase().startsWith(prefix) ||
            advertisesControl) {
          _found[r.device.remoteId.str] = ScannedBee(r.device, r.rssi,
              advName: advName.isNotEmpty ? advName : name);
        }
      }
      notifyListeners();
    });

    await FlutterBluePlus.startScan(timeout: timeout);
    await FlutterBluePlus.isScanning.where((s) => s == false).first;
    if (_link == LinkState.scanning) _setLink(LinkState.idle);
  }

  Future<void> stopScan() async {
    await FlutterBluePlus.stopScan();
    if (_link == LinkState.scanning) _setLink(LinkState.idle);
  }

  // ---- connect / discover ---------------------------------------------------
  Future<void> connect(BluetoothDevice device, {String advName = ''}) async {
    await stopScan();
    _device = device;
    _connectedAdvName = advName;
    _setLink(LinkState.connecting);

    _connSub?.cancel();
    _connSub = device.connectionState.listen((s) {
      if (s == BluetoothConnectionState.disconnected) {
        _setLink(LinkState.disconnected);
      }
    });

    try {
      await device.connect(timeout: const Duration(seconds: 12));
      // Larger MTU = fewer chunks per scan batch (firmware asks for 247).
      if (defaultTargetPlatform == TargetPlatform.android) {
        await device.requestMtu(247);
        // The BEE gates every control write behind an ENCRYPTED link (WRITE_ENC). Bond up
        // front so commands/config/WiFi creds never attempt a plaintext write. "Just Works"
        // pairing is silent (no PIN) for a NoInputNoOutput peripheral; bonds persist both
        // sides, so this is a no-op on reconnect. iOS bonds transparently on first gated op.
        try {
          if (await device.bondState.first != BluetoothBondState.bonded) {
            await device.createBond();
          }
        } catch (e) {
          debugPrint('bond: $e'); // already bonding / vendor quirk — the write will still elevate
        }
      }
      final services = await device.discoverServices();
      await _wireNotifications(services);
      _setLink(LinkState.connected);
    } catch (e) {
      debugPrint('connect failed: $e');
      _setLink(LinkState.disconnected);
    }
  }

  Future<void> disconnect() async {
    for (final s in _subs) {
      s.cancel();
    }
    _subs.clear();
    await _device?.disconnect();
    _device = null;
    _obs.clear();
    _peers.clear();
    _alerts.clear();
    vpet = null;
    beaconPreset = null;
    weaponArm = null;
    _setLink(LinkState.idle);
  }

  BluetoothCharacteristic? _command;
  BluetoothCharacteristic? _config;
  BluetoothCharacteristic? _netscanTarget;
  BluetoothCharacteristic? _vpetInteract;

  Future<void> _wireNotifications(List<BluetoothService> services) async {
    for (final svc in services) {
      for (final c in svc.characteristics) {
        final u = c.uuid.str128.toLowerCase();
        if (u == BeeGatt.chrCommand.toLowerCase()) _command = c;
        if (u == BeeGatt.chrConfig.toLowerCase()) _config = c;
        if (u == BeeGatt.chrNetscanTarget.toLowerCase()) _netscanTarget = c;
        if (u == BeeGatt.chrVpetInteract.toLowerCase()) _vpetInteract = c;

        if (u == BeeGatt.chrScanStream.toLowerCase()) {
          await _subscribe(c, _onScanStream);
        } else if (u == BeeGatt.chrVpetStats.toLowerCase()) {
          await _subscribe(c, _onVpetStats);
        } else if (u == BeeGatt.chrMetrics.toLowerCase()) {
          await _subscribe(c, _onMetrics);
        } else if (u == BeeGatt.chrStatus.toLowerCase()) {
          await _subscribe(c, _onStatus);
        } else if (u == BeeGatt.chrNetscanStatus.toLowerCase()) {
          await _subscribe(c, _onNetscanStatus);
        } else if (u == BeeGatt.chrBattery.toLowerCase()) {
          await _subscribe(c, _onBattery);
        }
      }
    }
  }

  Future<void> _subscribe(
      BluetoothCharacteristic c, void Function(Uint8List) handler) async {
    await c.setNotifyValue(true);
    _subs.add(c.onValueReceived.listen((v) => handler(Uint8List.fromList(v))));
  }

  // ---- notification handlers ------------------------------------------------
  void _onScanStream(Uint8List frame) {
    final res = parseChunk(frame);
    if (res == null) return;
    if (!res.crcOk) {
      chunkCrcErrors++;
      notifyListeners();
      return;
    }
    for (final o in res.batch.observations) {
      if (o.isPeer) {
        final p = _peers.putIfAbsent(o.originId, () => PeerState(o.originId));
        p.obs['${o.kind.name}:${o.macString}'] = o;
        p.recordCount++;
        p.lastSeen = DateTime.now();
      } else {
        _obs['${o.kind.name}:${o.macString}'] = o;
      }
      if (o.kind == ObsKind.anomaly) _logAlert(o); // history survives MAC-dedup (local + peer)
    }
    for (final v in res.batch.vpets) {
      // Peer moods are attributed to their origin; origin-0 (rare here) refreshes the ring.
      if (v.isPeer) {
        final p = _peers.putIfAbsent(v.originId, () => PeerState(v.originId));
        p.vpet = v;
        p.lastSeen = DateTime.now();
      } else {
        vpet = v;
      }
    }
    notifyListeners();
  }

  void _onVpetStats(Uint8List b) {
    // Dedicated VPet Stats characteristic = this BEE only (origin 0). Byte order mirrors
    // tlv_encode_vpet / notify_vpet: mood, forage, alertness, bond, resonance, stasis.
    if (b.length < 6) return;
    final mood = b[0] < VpetMood.values.length ? VpetMood.values[b[0]] : VpetMood.dormant;
    vpet = VpetState(
      mood: mood,
      forage: b[1],
      alertness: b[2],
      bond: b[3],
      resonance: b[4],
      stasis: b[5] != 0,
    );
    notifyListeners();
  }

  void _onMetrics(Uint8List b) {
    if (b.length < 12) return;
    final d = ByteData.sublistView(b);
    metrics = (
      uptimeS: d.getUint32(0, Endian.little),
      freeHeap: d.getUint32(4, Endian.little),
      busDrops: d.getUint32(8, Endian.little),
    );
    notifyListeners();
  }

  void _onStatus(Uint8List b) {
    if (b.length < 2) return;
    radioStatus = (mode: b[0], channel: b[1]);
    // Byte 2 (newer firmware) carries the weapon-arm flags: bit0 deauth, bit1 badusb.
    if (b.length >= 3) {
      weaponArm = (deauth: (b[2] & 0x01) != 0, badusb: (b[2] & 0x02) != 0);
    }
    notifyListeners();
  }

  void _onNetscanStatus(Uint8List b) {
    final s = parseNetscanStatus(b);
    if (s == null) return;
    netscanStatus = s;
    notifyListeners();
  }

  void _onBattery(Uint8List b) {
    if (b.isEmpty) return;
    batteryPct = b[0];
    notifyListeners();
  }

  // ---- writes (the app's control surface) -----------------------------------
  Future<void> sendCommand(BeeCommand cmd, {int? a, int? b}) async {
    await _command?.write(buildCommand(cmd, a: a, b: b), withoutResponse: false);
  }

  Future<void> sendDeauthFire({
    required List<int> bssid,
    required List<int> client,
    required int channel,
    required int count,
  }) async {
    await _command?.write(
      buildDeauthFire(bssid: bssid, client: client, channel: channel, count: count),
      withoutResponse: false,
    );
  }

  /// Write a config key. Rejects the weapon gates locally too — ble_bridge would refuse
  /// them anyway, so we fail fast and keep the intent (arm on the device) honest.
  Future<bool> sendConfig(BeeConfigKey key, int value) async {
    if (key.isGatedOverBle) return false;
    await _config?.write(buildConfig(key, value), withoutResponse: false);
    return true;
  }

  /// Whether the connected BEE exposes the netscan-target characteristic (newer firmware).
  bool get supportsNetscanTarget => _netscanTarget != null;

  /// Push a chosen network to the BEE's RAM-only target store. Empty ssid clears it.
  /// The characteristic is WRITE_ENC, so this rides the bonded/encrypted link (Just Works
  /// today; MITM-authenticated QR/OOB pairing is the tracked hardening follow-up).
  Future<bool> setNetscanTarget(String ssid, String pass) async {
    final tgt = _netscanTarget;
    if (tgt == null) return false;
    await tgt.write(buildNetscanTarget(ssid, pass), withoutResponse: false);
    return true;
  }

  /// Full picker flow: set the target, ensure netscan is enabled, then start the scan with the
  /// chosen preset (Full / Ping / a single-port sweep) — the preset rides the START command's
  /// `a` operand (see [ScanPreset]). Defaults to a full scan.
  Future<bool> startNetscanOn(String ssid, String pass,
      {ScanPreset preset = ScanPreset.full}) async {
    if (!await setNetscanTarget(ssid, pass)) return false;
    await sendConfig(BeeConfigKey.netscanEnabled, 1); // opt-in (not a gated key)
    await sendCommand(BeeCommand.netscanStart, a: preset.arg);
    return true;
  }

  /// Set the Stealth Mode beacon cadence (writes CFG_BEACON_MS — a benign, non-gated key).
  /// Dark (0) makes the BEE mesh-silent; its own mood view here keeps updating regardless.
  Future<bool> setBeaconPreset(StealthPreset p) async {
    final ok = await sendConfig(BeeConfigKey.beaconMs, p.ms);
    if (ok) {
      beaconPreset = p;
      notifyListeners();
    }
    return ok;
  }

  Future<void> petBee() async {
    // Any write to the interact characteristic counts as a pet. The firmware declares
    // it WRITE (with response), not WRITE_NR — so withoutResponse must be false, or
    // flutter_blue_plus throws "WRITE_NO_RESPONSE property is not supported".
    await _vpetInteract?.write([1], withoutResponse: false);
  }

  void _setLink(LinkState s) {
    _link = s;
    notifyListeners();
  }

  @override
  void dispose() {
    _peerReaper?.cancel();
    _scanSub?.cancel();
    _connSub?.cancel();
    for (final s in _subs) {
      s.cancel();
    }
    super.dispose();
  }
}
