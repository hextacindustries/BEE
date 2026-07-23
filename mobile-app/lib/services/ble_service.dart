// BleService — the Queen link. Scans for BEEs, connects, and bridges the GATT contract
// (protocol/gatt.dart) to app state: it subscribes to ScanStream/VPet/Metrics/Status
// notifications, decodes them via the protocol layer, and exposes command/config writes.
//
// A ChangeNotifier for now (ListenableBuilder in the UI); migrates cleanly to Riverpod
// when the app grows. All BLE plumbing lives here — screens never touch flutter_blue_plus.
import 'dart:async';
import 'dart:convert';
import 'package:flutter/foundation.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../protocol/gatt.dart';
import '../protocol/chunk.dart';
import '../protocol/wire.dart';
import '../protocol/msg.dart';
import '../models/observation.dart';
import 'shadow_alerts.dart';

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

/// A paired peer BEE (directed messaging, MVP #8). Phone-local mirror of a friend the connected
/// BEE was taught via AddFriend — kept so the UI can list pairings and attach a nickname. The
/// authoritative store is the BEE's NVS friend table; this is a convenience cache + name map.
class Friend {
  final int nodeId; // == the peer's gossip origin_id
  final Uint8List pubkey; // 32-byte X25519 public key (scanned from the peer's QR)
  String nick;
  Friend({required this.nodeId, required this.pubkey, this.nick = ''});

  String get code => nodeId.toRadixString(16).padLeft(4, '0').toUpperCase();
  String get label => nick.isNotEmpty ? nick : 'BEE-$code';

  Map<String, dynamic> toJson() => {'id': nodeId, 'k': base64Url.encode(pubkey), 'n': nick};
  static Friend fromJson(Map<String, dynamic> j) =>
      Friend(nodeId: j['id'] as int, pubkey: base64Url.decode(j['k'] as String), nick: (j['n'] as String?) ?? '');
}

/// Delivery state of an outbound message (M6). Inbound messages leave [ChatMessage.state] null.
enum SendState { sending, delivered, failed }

/// One line in a directed-message conversation. Session-scoped (cleared on disconnect) — MVP has
/// no on-phone message history store. `mine` = sent from here; else received on MsgStream.
class ChatMessage {
  final String text;
  final bool mine;
  final int msgId;
  final DateTime at;
  SendState? state; // null for inbound; outbound walks sending → delivered/failed via chrMsgStatus
  ChatMessage({required this.text, required this.mine, this.msgId = 0, this.state})
      : at = DateTime.now();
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

  // Shadow hits deduped by device MAC — unlike the append-only alert log, a shadowing device
  // is ONE row whose score/counters climb as it re-alerts. Newest-first on read.
  final Map<String, Observation> _shadows = {};
  List<Observation> get shadows {
    final v = _shadows.values.toList();
    v.sort((a, b) => (b.shadowScore ?? 0).compareTo(a.shadowScore ?? 0));
    return List.unmodifiable(v);
  }

  void _logAlert(Observation o) {
    _alerts.add(AlertEntry(o));
    if (_alerts.length > _alertCap) _alerts.removeRange(0, _alerts.length - _alertCap);
  }

  // Apple Find My devices are detection-only/ambient (they rotate their address and can't be
  // correlated or attributed), so they never enter the threat-alert stream. We keep a short-TTL
  // map of the addresses seen so the dashboard can show an approximate nearby-count.
  static const _findMyTtl = Duration(minutes: 2);
  final Map<String, DateTime> _findMy = {};

  /// Approximate count of Apple Find My devices seen within [_findMyTtl]. Reaps stale entries on
  /// read. Approximate by nature: a single device rotates its address, so it can be over-counted.
  int get findMyNearby {
    final cut = now().subtract(_findMyTtl);
    _findMy.removeWhere((_, t) => t.isBefore(cut));
    return _findMy.length;
  }

  /// Clock seam so presence/TTL are testable without real time. Defaults to wall-clock.
  @visibleForTesting
  DateTime Function() now = DateTime.now;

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
  bool _motionWasActive = false;
  void _reapPeers() {
    final before = _peers.length;
    _peers.removeWhere((_, p) => p.ageSeconds >= peerExpiry.inSeconds);
    var changed = _peers.length != before;
    // The motion latch relaxes on a clock, not an event, so repaint when it expires (or fires).
    final m = motionActive;
    if (m != _motionWasActive) {
      _motionWasActive = m;
      changed = true;
    }
    if (changed) notifyListeners();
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

  /// Capability/mode flags, read (never set) from the Status characteristic byte 2 (see
  /// _onStatus): whether deauth is present, and whether the BEE is in Ducky (hid) USB mode so a
  /// USBEE RUN will really type (else it's an audited dry-run). Firing is authorized by the
  /// app's confirm dialog, not a flag set here. Null until the first Status notify.
  ({bool deauthAvail, bool duckyLive})? caps;
  bool get deauthAvail => caps?.deauthAvail ?? false;
  /// True when the connected BEE is in Ducky (hid) USB mode — a RUN will inject real keystrokes.
  bool get duckyLive => caps?.duckyLive ?? false;
  /// True once the connected firmware reports the 3-byte Status frame (mode flags present).
  bool get reportsCaps => caps != null;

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

    // Tear down any prior connection's notification listeners BEFORE re-wiring. flutter_blue_plus'
    // `onValueReceived` is a filter over a GLOBAL event stream keyed by remoteId+UUID, so a stale
    // subscription from an earlier connect() keeps firing after reconnect — leaving two live
    // listeners per characteristic and duplicating every notification (messages, obs, vpet). A
    // reconnect that doesn't pass through disconnect() (re-tap, auto-reconnect) would otherwise
    // accumulate these. Idempotent: safe on a first connect too.
    for (final s in _subs) {
      s.cancel();
    }
    _subs.clear();
    _command = _config = _netscanTarget = _vpetInteract = null;
    _identity = _addFriend = _removeFriend = _sendMsg = null;

    _device = device;
    _connectedAdvName = advName;
    _setLink(LinkState.connecting);

    _connSub?.cancel();
    _connSub = device.connectionState.listen((s) {
      if (s == BluetoothConnectionState.disconnected) {
        _setLink(LinkState.disconnected);
        // Background delivery: stop holding connected-device foreground-service priority once
        // the link is actually gone, whether it dropped on its own or the operator disconnected.
        unawaited(ShadowAlerts.instance.stopBackgroundService());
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
      // Background delivery: a shadow alert only reaches the operator if Android hasn't
      // deprioritized the app, which it will within minutes of backgrounding unless a
      // foreground service holds connected-device priority. Start it now that the link is
      // genuinely up; stopped in the drop-detector above and in disconnect() below.
      unawaited(ShadowAlerts.instance.startBackgroundService());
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
    unawaited(ShadowAlerts.instance.stopBackgroundService());
    await _device?.disconnect();
    _device = null;
    _obs.clear();
    _peers.clear();
    _alerts.clear();
    _findMy.clear();
    _threads.clear(); // conversations are session-scoped (no on-phone history store yet)
    _outbox.clear();
    myIdentity = null;
    _identity = _addFriend = _removeFriend = _sendMsg = null;
    vpet = null;
    beaconPreset = null;
    caps = null;
    _pcapOn = false;
    _setLink(LinkState.idle);
  }

  BluetoothCharacteristic? _command;
  BluetoothCharacteristic? _config;
  BluetoothCharacteristic? _netscanTarget;
  BluetoothCharacteristic? _vpetInteract;
  BluetoothCharacteristic? _identity;   // read: connected BEE's Identity (→ QR)
  BluetoothCharacteristic? _addFriend;  // write: teach the BEE a peer's key
  BluetoothCharacteristic? _removeFriend; // write: make the BEE forget a peer's key (unpair)
  BluetoothCharacteristic? _sendMsg;    // write: seal + send a directed message

  // ---- directed messaging (MVP #8) ------------------------------------------
  /// The connected BEE's own identity, read on connect — rendered as a pairing QR so *another*
  /// operator can scan it and teach their BEE about this one. Null until read (or on old firmware).
  BeeIdentity? myIdentity;
  bool get supportsMessaging => _sendMsg != null;

  // Phone-local friend cache (persisted) + per-peer session conversations.
  final Map<int, Friend> _friends = {};
  List<Friend> get friends =>
      _friends.values.toList()..sort((a, b) => a.label.toLowerCase().compareTo(b.label.toLowerCase()));
  Friend? friend(int nodeId) => _friends[nodeId];

  final Map<int, List<ChatMessage>> _threads = {};
  List<ChatMessage> thread(int nodeId) => List.unmodifiable(_threads[nodeId] ?? const []);

  // M6: outbound messages awaiting a delivery receipt, keyed by app-assigned msg_id (globally
  // unique across peers). Seeded from the clock so ids don't collide across app restarts.
  final Map<int, ChatMessage> _outbox = {};
  int _nextMsgId = DateTime.now().millisecondsSinceEpoch & 0xFFFF;
  int _allocMsgId() {
    final id = _nextMsgId;
    _nextMsgId = (_nextMsgId + 1) & 0xFFFF;
    return id;
  }

  Future<void> _wireNotifications(List<BluetoothService> services) async {
    for (final svc in services) {
      for (final c in svc.characteristics) {
        final u = c.uuid.str128.toLowerCase();
        if (u == BeeGatt.chrCommand.toLowerCase()) _command = c;
        if (u == BeeGatt.chrConfig.toLowerCase()) _config = c;
        if (u == BeeGatt.chrNetscanTarget.toLowerCase()) _netscanTarget = c;
        if (u == BeeGatt.chrVpetInteract.toLowerCase()) _vpetInteract = c;
        if (u == BeeGatt.chrIdentity.toLowerCase()) _identity = c;
        if (u == BeeGatt.chrAddFriend.toLowerCase()) _addFriend = c;
        if (u == BeeGatt.chrRemoveFriend.toLowerCase()) _removeFriend = c;
        if (u == BeeGatt.chrSendMsg.toLowerCase()) _sendMsg = c;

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
        } else if (u == BeeGatt.chrMsgStream.toLowerCase()) {
          await _subscribe(c, _onMsgStream);
        } else if (u == BeeGatt.chrMsgStatus.toLowerCase()) {
          await _subscribe(c, _onMsgStatus);
        }
      }
    }
    await _readMyIdentity(); // best-effort: makes this BEE's pairing QR available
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
      ingest(o);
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

  /// Route one observation from the scan stream. Exposed for tests; production drives it from
  /// [_onScanStream]. Shadows go to their own table; Find My anomalies feed the ambient
  /// nearby-count; every other anomaly lands in the threat-alert log.
  @visibleForTesting
  void ingest(Observation o) {
    if (o.kind == ObsKind.shadow) {
      _shadows[o.macString] = o;
      ShadowAlerts.instance.onShadow(o);
      return; // shadows live in their own table, not the scan tables or alert log
    }
    if (o.isPeer) {
      final p = _peers.putIfAbsent(o.originId, () => PeerState(o.originId));
      p.obs['${o.kind.name}:${o.macString}'] = o;
      p.recordCount++;
      p.lastSeen = DateTime.now();
    } else {
      _obs['${o.kind.name}:${o.macString}'] = o;
    }
    if (o.kind == ObsKind.anomaly) {
      if (o.anomKind == AnomSubtype.bleAirtag) {
        _findMy[o.macString] = now(); // ambient presence, never a threat alert
      } else {
        _logAlert(o); // history survives MAC-dedup (local + peer)
      }
    }
    if (o.kind == ObsKind.csiEvent) _recordMotion(o); // trip the CSI motion wire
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
    // Byte 2 (newer firmware) carries capability/mode flags: bit0 deauth present, bit1 Ducky
    // (hid) mode live — a USBEE RUN will really type when set, else it's a dry-run.
    if (b.length >= 3) {
      caps = (deauthAvail: (b[2] & 0x01) != 0, duckyLive: (b[2] & 0x02) != 0);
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

  /// A decrypted inbound directed message (the BEE already opened the seal). Append it to the
  /// sender's thread; an unknown sender still shows up as a bare "BEE-XXXX" conversation.
  void _onMsgStream(Uint8List b) {
    final m = InboundMsg.parse(b);
    if (m == null) return;
    (_threads[m.srcId] ??= []).add(ChatMessage(text: m.text, mine: false, msgId: m.msgId));
    notifyListeners();
  }

  /// A delivery receipt (M6) for a message we sent — walk the matching outbound bubble to its
  /// terminal state. Correlated by the app-assigned msg_id (globally unique across peers).
  void _onMsgStatus(Uint8List b) {
    final s = MsgStatus.parse(b);
    if (s == null) return;
    final msg = _outbox[s.msgId];
    if (msg == null) return;
    msg.state = s.state == MsgState.delivered ? SendState.delivered : SendState.failed;
    if (msg.state == SendState.delivered) _outbox.remove(s.msgId); // keep failed for a retry lookup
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

  /// Write a config key. Rejects the firing gates locally too — ble_bridge would refuse
  /// them anyway, so we fail fast. usb.mode is NOT a firing gate: it's the modal port selector.
  Future<bool> sendConfig(BeeConfigKey key, int value) async {
    if (key.isGatedOverBle) return false;
    await _config?.write(buildConfig(key, value), withoutResponse: false);
    return true;
  }

  /// Switch the BEE's USB personality: PCAP/console (cdc) <-> Ducky (hid). This is a modal
  /// port selector, not a weapon — but it's latched at boot, so the firmware persists it and
  /// REBOOTS to re-enumerate USB. Expect the link to drop and the bonded BEE to reconnect a few
  /// seconds later in the new mode. Being in Ducky mode is what makes a USBEE RUN really type.
  Future<bool> setUsbMode({required bool ducky}) =>
      sendConfig(BeeConfigKey.usbMode, ducky ? 1 : 0);

  // ---- PCAP capture control (writes to the BEE's microSD, not BLE) ------------
  // The BEE writes the capture to a .pcap on its microSD (/pcaps); the phone can't see the frames,
  // only arm the tap. There's no pcap bit in the BLE Status characteristic, so `_pcapOn` tracks the
  // app's last intent (persisted in NVS on the BEE) rather than a read-back — it resets on disconnect.
  bool _pcapOn = false;
  int _pcapChannel = 0; // 0 = follow the radio home channel
  bool get pcapOn => _pcapOn;
  int get pcapChannel => _pcapChannel;

  Future<void> setPcapCapture(bool on) async {
    if (await sendConfig(BeeConfigKey.pcapEnabled, on ? 1 : 0)) {
      _pcapOn = on;
      notifyListeners();
    }
  }

  Future<void> setPcapChannel(int ch) async {
    if (await sendConfig(BeeConfigKey.pcapChannel, ch)) {
      _pcapChannel = ch;
      notifyListeners();
    }
  }

  // ---- CSI motion tripwire ---------------------------------------------------
  // CSI events arrive as csiEvent observations on the ScanStream (TLV_CSI, mac + doppler_cq). We
  // surface them as a tripwire: `motionActive` latches for [motionHold] after each event so the
  // UI can flash, then relaxes. The BEE exposes no CSI bit in Status, so `_csiOn` tracks the app's
  // arm intent (persisted in NVS on the BEE, like pcap) rather than a read-back; resets on disconnect.
  bool _csiOn = false;
  bool get csiOn => _csiOn;
  DateTime? _lastMotionAt;
  DateTime? get lastMotionAt => _lastMotionAt;
  int motionCount = 0; // events seen this session
  Observation? lastMotion; // source AP + doppler intensity of the most recent event
  static const motionHold = Duration(seconds: 8);
  bool get motionActive =>
      _lastMotionAt != null && DateTime.now().difference(_lastMotionAt!) < motionHold;

  Future<void> setCsiCapture(bool on) async {
    if (await sendConfig(BeeConfigKey.csiEnabled, on ? 1 : 0)) {
      _csiOn = on;
      notifyListeners();
    }
  }

  /// Fold a CSI observation into the tripwire state. Called from _onScanStream for both local
  /// and peer origins — any BEE's motion event trips the wire.
  void _recordMotion(Observation o) {
    _lastMotionAt = DateTime.now();
    motionCount++;
    lastMotion = o;
  }

  // ---- expert setting: suppress the pre-fire confirmation dialog --------------
  // Off by default: the app warns/confirms before every deauth FIRE and USBEE RUN (the ethical
  // duty to warn). An experienced operator can turn it off to skip the nag on repeated use.
  static const _skipConfirmKey = 'skipFireConfirm';
  bool _skipFireConfirm = false;
  bool get skipFireConfirm => _skipFireConfirm;

  Future<void> loadSkipFireConfirm() async {
    final prefs = await SharedPreferences.getInstance();
    _skipFireConfirm = prefs.getBool(_skipConfirmKey) ?? false;
    notifyListeners();
  }

  Future<void> setSkipFireConfirm(bool v) async {
    _skipFireConfirm = v;
    final prefs = await SharedPreferences.getInstance();
    await prefs.setBool(_skipConfirmKey, v);
    notifyListeners();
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

  // ---- directed messaging: identity, pairing, send (MVP #8) -----------------
  static const _friendsKey = 'friends_v1';

  /// Load the phone-local friend cache (nicknames + keys) from prefs. Call once at startup.
  Future<void> loadFriends() async {
    final prefs = await SharedPreferences.getInstance();
    final raw = prefs.getString(_friendsKey);
    if (raw != null) {
      try {
        for (final j in (jsonDecode(raw) as List).cast<Map<String, dynamic>>()) {
          final f = Friend.fromJson(j);
          _friends[f.nodeId] = f;
        }
      } catch (e) {
        debugPrint('friends load: $e'); // corrupt/legacy blob — start empty rather than crash
      }
    }
    notifyListeners();
  }

  Future<void> _saveFriends() async {
    final prefs = await SharedPreferences.getInstance();
    await prefs.setString(_friendsKey, jsonEncode(_friends.values.map((f) => f.toJson()).toList()));
  }

  /// Read the connected BEE's Identity characteristic → [myIdentity] (rendered as a pairing QR).
  Future<void> _readMyIdentity() async {
    final c = _identity;
    if (c == null) return;
    try {
      final v = await c.read();
      myIdentity = BeeIdentity.parse(Uint8List.fromList(v));
    } catch (e) {
      debugPrint('identity read: $e');
    }
    notifyListeners();
  }

  /// Pair a peer scanned from its QR: teach the connected BEE the peer's key (AddFriend, WRITE_ENC)
  /// and cache it locally. Returns false if messaging is unsupported or the write fails. Idempotent —
  /// re-pairing updates the key and preserves any nickname.
  Future<bool> pairFriend(BeeIdentity peer, {String? nick}) async {
    final c = _addFriend;
    if (c == null) return false;
    try {
      await c.write(buildAddFriend(nodeId: peer.nodeId, pubkey: peer.pubkey), withoutResponse: false);
    } catch (e) {
      debugPrint('addFriend write: $e');
      return false;
    }
    final existing = _friends[peer.nodeId];
    _friends[peer.nodeId] = Friend(
      nodeId: peer.nodeId,
      pubkey: peer.pubkey,
      nick: nick?.trim().isNotEmpty == true ? nick!.trim() : (existing?.nick ?? ''),
    );
    await _saveFriends();
    notifyListeners();
    return true;
  }

  Future<void> renameFriend(int nodeId, String nick) async {
    final f = _friends[nodeId];
    if (f == null) return;
    f.nick = nick.trim();
    await _saveFriends();
    notifyListeners();
  }

  /// Unpair a peer: tell the connected BEE to forget its key (RemoveFriend — reclaims the NVS
  /// friend slot so the 32-slot table can't silently fill) and drop the phone-local cache +
  /// conversation. The BEE write is best-effort: if we're not connected (or on old firmware) the
  /// local entry is still removed so it leaves the chat list. Returns true if the BEE was told.
  Future<bool> unpairFriend(int nodeId) async {
    bool toldBee = false;
    final c = _removeFriend;
    if (c != null) {
      try {
        await c.write(buildRemoveFriend(nodeId: nodeId), withoutResponse: false);
        toldBee = true;
      } catch (e) {
        debugPrint('removeFriend write: $e');
      }
    }
    _friends.remove(nodeId);
    _threads.remove(nodeId);
    await _saveFriends();
    notifyListeners();
    return toldBee;
  }

  /// Send a directed message to a paired peer. The BEE seals + routes it over the mesh and retries
  /// until the recipient ACKs; the returned bubble tracks that (sending → delivered/failed via
  /// chrMsgStatus). We echo it into the local thread. Returns false if unsupported, empty/over-cap,
  /// or the BLE write itself fails.
  Future<bool> sendMessage(int destId, String text) async {
    final c = _sendMsg;
    if (c == null) return false;
    final msgId = _allocMsgId();
    final frame = buildSendMsg(destId: destId, msgId: msgId, text: text);
    if (frame.isEmpty) return false; // empty or > msgTextMax UTF-8 bytes
    final msg = ChatMessage(text: text, mine: true, msgId: msgId, state: SendState.sending);
    try {
      await c.write(frame, withoutResponse: false);
    } catch (e) {
      debugPrint('sendMsg write: $e');
      msg.state = SendState.failed; // the BEE never got the write — surface it, don't fake "sent"
      (_threads[destId] ??= []).add(msg);
      notifyListeners();
      return false;
    }
    _outbox[msgId] = msg; // await the delivery receipt
    (_threads[destId] ??= []).add(msg);
    notifyListeners();
    return true;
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
