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
import '../bee_names.dart';
import 'shadow_alerts.dart';
import '../feature_flags.dart';

enum LinkState { idle, scanning, connecting, connected, disconnected }

/// A swarm member heard *through* the connected BEE's mesh, attributed by origin_id (the
/// low 16 bits of that BEE's MAC, carried in the gossip frame and surfaced to the phone via
/// TLV_ORIGIN markers). Not a BLE connection — this is the mesh view the Queen aggregates.
class PeerState {
  final int originId;
  VpetState? vpet; // latest attributed mood, if the peer has beaconed one
  String? name; // swarm operator name (TLV_NAME), if this peer is claimed + named
  DateTime lastSeen;
  int recordCount; // attributed records seen from this peer (this session)
  final Map<String, Observation> obs = {}; // attributed observations, keyed "kind:mac"

  PeerState(this.originId) : lastSeen = DateTime.now(), recordCount = 0;

  /// 4-hex mesh code shown in the UI (e.g. "A524").
  String get code => originId.toRadixString(16).padLeft(4, '0').toUpperCase();

  /// Display label: the operator name if the peer has one, else "BEE-<code>".
  String get label => (name != null && name!.isNotEmpty) ? name! : 'BEE-$code';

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

  // Set when the last connect attempt failed in a way we can explain — currently 'claimed'
  // (the BEE is owned by another phone and dropped us). Null on success / plain failure.
  // Cleared at the start of each connect(); the UI reads + clears it after showing a banner.
  String? _lastConnectError;
  String? get lastConnectError => _lastConnectError;
  void clearConnectError() {
    _lastConnectError = null;
    notifyListeners();
  }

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

  // ---- session-only netscan passphrase cache ({ssid -> passphrase}) ---------
  // In-memory ONLY — Wi-Fi passphrases are never written to disk. Lets the netscan picker
  // prefill a network's passphrase so re-scanning the same AP doesn't re-prompt for it.
  // Cleared when the app process dies (a fresh BleService starts empty).
  final Map<String, String> _netscanPass = {};

  String? netscanPassFor(String ssid) => _netscanPass[ssid.trim()];

  void rememberNetscanPass(String ssid, String pass) {
    final s = ssid.trim();
    if (s.isEmpty) return;
    if (pass.isEmpty) {
      _netscanPass.remove(s);
    } else {
      _netscanPass[s] = pass;
    }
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

  // Wall-clock last-seen per local observation, keyed "kind:mac" (same key as [_obs]).
  // Display-only — dedup/ordering on the wire use per-origin seq, never this.
  final Map<String, DateTime> _seenAt = {};
  DateTime? seenAt(String key) => _seenAt[key];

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
    unawaited(_loadPins());
  }

  // ---- phone-local pin store (survives Clear History, persisted across reconnect) -----
  static const _pinsPrefsKey = 'recon_pins_v1';
  final Map<String, PinnedObs> _pins = {};

  Future<void> _loadPins() async {
    final p = await SharedPreferences.getInstance();
    final raw = p.getString(_pinsPrefsKey);
    if (raw == null) return;
    for (final e in (jsonDecode(raw) as List)) {
      final po = PinnedObs.fromJson(e as Map<String, dynamic>);
      _pins[po.key] = po;
    }
    notifyListeners();
  }

  Future<void> _savePins() async {
    final p = await SharedPreferences.getInstance();
    await p.setString(_pinsPrefsKey, jsonEncode(_pins.values.map((e) => e.toJson()).toList()));
  }

  bool isPinned(String key) => _pins.containsKey(key);
  List<PinnedObs> pinnedFor(ObsKind k) =>
      _pins.values.where((p) => p.kindIndex == k.index).toList();

  Future<void> pin(Observation o) async {
    final key = '${o.kind.name}:${o.macString}';
    final label = o.ssid?.isNotEmpty == true ? o.ssid! : (o.name ?? o.macString);
    final seen = _seenAt[key] ?? now();
    _pins[key] = PinnedObs(
        key, o.kind.index, label, o.rssi, now().millisecondsSinceEpoch, seen.millisecondsSinceEpoch);
    await _savePins();
    notifyListeners();
  }

  Future<void> unpin(String key) async {
    _pins.remove(key);
    await _savePins();
    notifyListeners();
  }

  // ---- clear-history commands -------------------------------------------------
  /// Tell the BEE to clear its AP/STA history, then drop the live wifi entries. A pinned
  /// entry's metadata survives independently in the pin store ([isPinned]/[pinnedFor]) —
  /// this only clears the working scan-table view.
  Future<void> clearWifiHistory() async {
    try {
      await sendCommand(BeeCommand.clearAps);
    } catch (e) {
      // No connected characteristic (e.g. disconnected) — the wire write no-ops,
      // but the local view still clears below.
      debugPrint('clearWifiHistory command write: $e');
    }
    _obs.removeWhere((k, o) => o.kind == ObsKind.wifiAp || o.kind == ObsKind.wifiSta);
    _seenAt.removeWhere((k, _) => k.startsWith('wifiAp:') || k.startsWith('wifiSta:'));
    notifyListeners();
  }

  /// Tell the BEE to clear its BLE device history, then drop the live BLE entries. A pinned
  /// entry's metadata survives independently in the pin store ([isPinned]/[pinnedFor]) —
  /// this only clears the working scan-table view.
  Future<void> clearBleHistory() async {
    try {
      await sendCommand(BeeCommand.clearBle);
    } catch (e) {
      // No connected characteristic (e.g. disconnected) — the wire write no-ops,
      // but the local view still clears below.
      debugPrint('clearBleHistory command write: $e');
    }
    _obs.removeWhere((k, o) => o.kind == ObsKind.bleDev);
    _seenAt.removeWhere((k, _) => k.startsWith('bleDev:'));
    notifyListeners();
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
    // Reflect 'connecting' the instant a BEE is tapped — BEFORE the async stopScan/teardown below —
    // so the picker shows feedback immediately (no "did my tap do anything?" dead time) and taps
    // during the attempt are ignored.
    _device = device;
    _connectedAdvName = advName;
    _setLink(LinkState.connecting);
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

    // Drop any prior drop-detector; we attach the new one ONLY after a confirmed connect (below).
    // _establish retries the whole bring-up and calls device.disconnect() between attempts; those
    // transient 'disconnected' events must NOT be observed, or a late one delivered after we reach
    // 'connected' would bounce the UI straight back to the picker ("connects then shows the connect
    // screen again").
    _connSub?.cancel();
    _connSub = null;

    _lastConnectError = null;
    try {
      final newlyBonded = await _establish(device);
      _setLink(LinkState.connected);
      // Background delivery: a shadow alert only reaches the operator if Android hasn't
      // deprioritized the app, which it will within minutes of backgrounding unless a
      // foreground service holds connected-device priority. Start it now that the link is
      // genuinely up; stopped below (dropped) and in disconnect() (user-initiated).
      unawaited(ShadowAlerts.instance.startBackgroundService());
      // Now that we're genuinely up, watch for a real drop. A fresh listener replays the CURRENT
      // state ('connected') first, so it won't self-trip; only a later transition to disconnected
      // fires. Any stale churn from _establish went to no listener and is gone.
      _connSub = device.connectionState.listen((s) {
        if (s == BluetoothConnectionState.disconnected && _link == LinkState.connected) {
          _setLink(LinkState.disconnected);
          unawaited(ShadowAlerts.instance.stopBackgroundService());
        }
      });
      // Claim/naming (fire-and-forget so it never blocks the UI reaching 'connected').
      unawaited(_postConnectClaim(device, newlyBonded, advName));
    } catch (e) {
      debugPrint('connect failed: $e');
      // Owner exclusivity: a BEE claimed by ANOTHER phone terminates our link during bring-up.
      // Heuristic — the BEE advertises a claimed name (not BEE-<code>) and we hold no bond, yet
      // the link wouldn't establish → surface it so the UI can explain rather than just "failed".
      if (advName.isNotEmpty && !_looksUnclaimed(advName)) {
        final bonded =
            (await device.bondState.first) == BluetoothBondState.bonded;
        if (!bonded) _lastConnectError = 'claimed';
      }
      if (_link == LinkState.connecting) _setLink(LinkState.disconnected);
    }
  }

  // After a successful connect: if we just freshly bonded an UNCLAIMED BEE (adv name BEE-<code>),
  // we are now its exclusive owner — assign it a swarm name from the wordlist so it stops being
  // a bare code. Already-named BEEs (returning owner, or renamed) are left untouched to avoid
  // clobbering; if such a BEE advertises a name we don't know locally yet, adopt it for display.
  Future<void> _postConnectClaim(
      BluetoothDevice device, bool newlyBonded, String advName) async {
    final id = device.remoteId.str;
    try {
      if (newlyBonded && _looksUnclaimed(advName)) {
        // Give the swarm a moment to relay its members' names to us (the BEE's resync replay +
        // gossip arrive on the scan stream just after we subscribe) so the pick can steer around
        // a name already in use nearby. Best-effort — see swarmKnownNames().
        await Future.delayed(const Duration(seconds: 2));
        if (_link != LinkState.connected) return; // dropped during the grace window
        final name = pickBeeName(swarmKnownNames());
        await setName(name);
      } else if (!_looksUnclaimed(advName) &&
          advName.isNotEmpty &&
          (_nicknames[id] == null || _nicknames[id]!.isEmpty)) {
        await setNickname(id, advName); // learn the BEE's hardware name for display
      }
    } catch (e) {
      debugPrint('post-connect claim/name: $e');
    }
  }

  /// Every BEE name this phone currently knows: swarm peers heard over the mesh (TLV_NAME records
  /// relayed by the connected BEE) plus this phone's own claimed/nicknamed BEEs. Used to steer
  /// auto-naming away from a name already in use so a fresh claim doesn't collide. Best-effort by
  /// nature — a peer we haven't heard yet, or an identical name living in a separate mesh that
  /// later merges with ours, is invisible here and can still collide.
  Set<String> swarmKnownNames() {
    final names = <String>{};
    for (final p in _peers.values) {
      final n = p.name;
      if (n != null && n.isNotEmpty) names.add(n);
    }
    names.addAll(_nicknames.values.where((n) => n.isNotEmpty));
    return names;
  }

  // A BEE still advertising a factory code (BEE-<6 digits>) is UNCLAIMED. Anything else is a
  // claimed operator name. (Legacy MAC-hex names like BEE-A3F2 contain letters → also "claimed"
  // -shaped, which is harmless: we simply don't auto-rename them.)
  bool _looksUnclaimed(String advName) =>
      RegExp(r'^BEE-\d{6}$').hasMatch(advName.trim());

  // Bring the link up, ENSURE it's bonded/encrypted, then discover + wire. Throws on failure so
  // connect() lands 'disconnected' honestly instead of a half-open link.
  // Returns whether a fresh bond was created during this bring-up (see _ensureBonded).
  Future<bool> _establish(BluetoothDevice device) async {
    // Android commonly fails the FIRST post-idle connection (GATT status 133) or drops the ACL
    // mid-bond — and the failure usually lands AFTER the raw connect(), in requestMtu/discoverServices.
    // The old code retried only device.connect(), so a single hiccup in those later steps aborted the
    // whole tap with no retry — the "first tap fails, second works" symptom. Retry the ENTIRE bring-up,
    // and disconnect() between attempts so Android hands us a fresh GATT client rather than the stale
    // 133 one. The labelled boundary stays in the final error so the picker banner names what failed.
    Object? lastErr;
    // A fresh bond can land on an attempt that then fails later in the bring-up (Android throws a
    // transient setNotifyValue GATT_REQUEST_NOT_SUPPORTED on the CCCD write right after bonding).
    // The bond PERSISTS, so the retry's _ensureBonded returns false — losing the "we just claimed
    // this" signal. Track it across ALL attempts so auto-naming still fires after such a retry.
    bool bondedThisCall = false;
    for (int attempt = 1; attempt <= 3; attempt++) {
      try {
        await device.connect(timeout: const Duration(seconds: 15));
        // Larger MTU = fewer chunks per scan batch (firmware asks for 247).
        if (defaultTargetPlatform == TargetPlatform.android) {
          try {
            await device.requestMtu(247);
          } catch (e) {
            throw Exception('requestMtu: $e');
          }
          if (await _ensureBonded(device)) bondedThisCall = true; // throws its own message on failure
        }
        final List<BluetoothService> services;
        try {
          services = await device.discoverServices();
        } catch (e) {
          throw Exception('discoverServices: $e');
        }
        await _wireNotifications(services);
        return bondedThisCall; // link fully up
      } catch (e) {
        lastErr = e;
        debugPrint('establish attempt $attempt: $e');
        // Tear down any half-wired listeners and close the GATT before the next attempt so we don't
        // stack duplicate subscriptions or reuse the failed client.
        for (final s in _subs) {
          s.cancel();
        }
        _subs.clear();
        try {
          await device.disconnect();
        } catch (_) {}
        if (attempt < 3) await Future.delayed(const Duration(milliseconds: 800));
      }
    }
    throw Exception('establish failed after 3 attempts: $lastErr');
  }

  // The BEE gates EVERY control write behind WRITE_ENC, so the link must be genuinely bonded/
  // encrypted or config/command writes are silently refused (reads + notifications still work,
  // which is exactly why an unbonded link *looks* connected — live stats arrive, but nothing you
  // set takes). We must NOT pretend success on timeout: land a real bond or throw. Repeated app
  // reinstalls clear the phone's bond while the BEE keeps its keys → a stale mismatch that connects
  // but can't encrypt; so if bonding won't complete, drop the phone-side bond and pair fresh.
  // Returns true if this call created a FRESH bond (the claim path — with the MITM-passkey
  // firmware the OS shows a PIN dialog and the user enters the code from the BEE's name), false
  // if the link was already bonded (a returning owner). connect() uses that to decide whether to
  // auto-assign a name to a just-claimed BEE.
  Future<bool> _ensureBonded(BluetoothDevice device) async {
    if (await device.bondState.first == BluetoothBondState.bonded) return false;
    for (var attempt = 0; attempt < 2; attempt++) {
      try {
        await device.createBond(); // MITM passkey now: OS shows a PIN dialog (enter BEE-<code>)
      } catch (e) {
        debugPrint('createBond: $e'); // already bonding / racing — the wait below decides
      }
      final st = await device.bondState
          .where((b) =>
              b == BluetoothBondState.bonded || b == BluetoothBondState.none)
          .first
          .timeout(const Duration(seconds: 25),
              onTimeout: () => BluetoothBondState.none);
      if (st == BluetoothBondState.bonded) return true;
      // Bond failed / was refused (often a stale mismatch): clear it and pair fresh once more.
      try {
        await device.removeBond();
      } catch (e) {
        debugPrint('removeBond: $e');
      }
      await Future.delayed(const Duration(milliseconds: 500));
    }
    throw Exception('link not bonded — control writes need an encrypted link');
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
    _seenAt.clear();
    _peers.clear();
    _alerts.clear();
    _findMy.clear();
    _threads.clear(); // conversations are session-scoped (no on-phone history store yet)
    _outbox.clear();
    myIdentity = null;
    _identity = _addFriend = _removeFriend = _sendMsg = null;
    vpet = null;
    beaconPreset = null;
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
    for (final n in res.batch.names) {
      // A swarm peer's operator name (TLV_NAME). node 0 would be this BEE's own name, which the
      // app already knows locally, so only attribute peers.
      if (n.nodeId != 0) {
        final p = _peers.putIfAbsent(n.nodeId, () => PeerState(n.nodeId));
        p.name = n.name;
        p.lastSeen = DateTime.now();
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
      // CYT ROLLBACK (DEFCON): shadow detection hidden behind kShadowEnabled. Firmware no
      // longer emits OBS_SHADOW, but drop defensively so a stray record never surfaces.
      if (kShadowEnabled) {
        _shadows[o.macString] = o;
        ShadowAlerts.instance.onShadow(o);
      }
      return; // shadows live in their own table, not the scan tables or alert log
    }
    if (o.isPeer) {
      final p = _peers.putIfAbsent(o.originId, () => PeerState(o.originId));
      p.obs['${o.kind.name}:${o.macString}'] = o;
      p.recordCount++;
      p.lastSeen = DateTime.now();
    } else {
      final key = '${o.kind.name}:${o.macString}';
      _obs[key] = o;
      _seenAt[key] = now().subtract(Duration(seconds: o.ageSeconds));
    }
    if (o.kind == ObsKind.anomaly) {
      if (o.anomKind == AnomSubtype.bleAirtag) {
        // CYT ROLLBACK (DEFCON): ambient Find My hidden behind kShadowEnabled. When off, drop
        // it entirely — it must NOT fall through to _logAlert and reappear as a threat.
        if (kShadowEnabled) _findMy[o.macString] = now();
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

  /// Assign/rename the connected BEE at the hardware level (CMD_SET_NAME, WRITE_ENC → owner
  /// only). The BEE persists it, advertises it, and gossips it to the swarm. We also mirror it
  /// into the phone-local name store so the UI reflects it immediately. Name is clamped to 20
  /// UTF-8 bytes by buildSetName. Throws if the write fails (e.g. link not the owner bond).
  Future<void> setName(String name) async {
    final c = _command;
    final id = _device?.remoteId.str;
    if (c == null || id == null) return;
    await c.write(buildSetName(name), withoutResponse: false);
    await setNickname(id, name); // reflect the new hardware name in the UI
  }

  /// Release the connected BEE: unbond it at the hardware level (CMD_RELEASE reverts it to
  /// UNCLAIMED and deletes its bond), then drop the phone-side bond and forget the local name so
  /// the BEE can be reclaimed by anyone. Best-effort per step so a later failure still cleans up.
  Future<void> releaseBee() async {
    final device = _device;
    final id = device?.remoteId.str;
    try {
      await sendCommand(BeeCommand.release);
    } catch (e) {
      debugPrint('release command: $e');
    }
    try {
      await device?.removeBond();
    } catch (e) {
      debugPrint('removeBond on release: $e');
    }
    if (id != null) await setNickname(id, null); // forget the local name
    await disconnect();
  }

  /// Write a config key. Rejects any gated key locally too — ble_bridge would refuse it
  /// anyway, so we fail fast.
  Future<bool> sendConfig(BeeConfigKey key, int value) async {
    if (key.isGatedOverBle) return false;
    final c = _config;
    if (c == null) return false;
    try {
      await c.write(buildConfig(key, value), withoutResponse: false);
      return true;
    } catch (e) {
      // A WRITE_ENC write is refused on an unencrypted link — don't report a phantom success.
      debugPrint('config write ${key.name}: $e');
      return false;
    }
  }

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
