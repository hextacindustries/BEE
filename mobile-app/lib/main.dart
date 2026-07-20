// PROJECT BEE — Queen Bee controller. Entry point + home dashboard (v1 scaffold).
// One BleService instance drives everything; the UI is ListenableBuilder over it.
//
// The private widgets below read the mutable global `bee` directly, so they must
// NOT be const: a const child is canonicalized to a single instance and the parent
// ListenableBuilder's rebuild would short-circuit on identical(old,new), freezing
// the subtree. We deliberately forgo const here and silence the const-preference
// lints for this file. (A later refactor could pass state down as params or give
// each card its own ListenableBuilder, restoring const.)
// ignore_for_file: prefer_const_constructors_in_immutables, prefer_const_constructors
import 'package:flutter/material.dart';

import 'services/ble_service.dart';
import 'protocol/wire.dart';
import 'models/observation.dart';

void main() {
  runApp(const QueenApp());
  bee.loadNicknames(); // restore phone-local BEE names ({remoteId -> nickname})
}

final bee = BleService();

// Rename a BEE (phone-local). Returns via the nickname store, which notifies the UI.
// Cancel → null (no change); Clear → '' (remove name); Save → the entered text.
Future<void> _renameBee(BuildContext context, String id, String? current) async {
  final controller = TextEditingController(text: current ?? '');
  final result = await showDialog<String>(
    context: context,
    builder: (ctx) => AlertDialog(
      title: const Text('Rename BEE'),
      content: TextField(
        controller: controller,
        autofocus: true,
        decoration: const InputDecoration(hintText: 'e.g. Hive Alpha'),
        onSubmitted: (v) => Navigator.pop(ctx, v),
      ),
      actions: [
        TextButton(onPressed: () => Navigator.pop(ctx), child: const Text('Cancel')),
        if ((current ?? '').isNotEmpty)
          TextButton(onPressed: () => Navigator.pop(ctx, ''), child: const Text('Clear')),
        FilledButton(
            onPressed: () => Navigator.pop(ctx, controller.text),
            child: const Text('Save')),
      ],
    ),
  );
  if (result != null) await bee.setNickname(id, result);
}

// Pick a WiFi AP as a netscan target: confirm (collect the SSID for a hidden AP and/or a
// passphrase if secured), then hand {SSID, pass} to the BEE and kick off the connect→
// port-scan run. A hidden AP has no SSID in its beacon, so the operator types it in — you
// have to know it to join anyway.
Future<void> _netscanPicker(BuildContext context, Observation ap) async {
  final messenger = ScaffoldMessenger.of(context);
  if (!bee.supportsNetscanTarget) {
    messenger.showSnackBar(const SnackBar(
        content: Text("This BEE's firmware has no netscan-target support.")));
    return;
  }
  final named = ap.ssid?.isNotEmpty ?? false;
  final hidden = !named || ap.isHidden;
  final ssidCtl = TextEditingController(text: named ? ap.ssid : '');
  final passCtl = TextEditingController();
  // Hidden APs: the encrypted flag is less reliable and the user is already typing the
  // SSID — always offer a passphrase field (leave it blank to join as open).
  final showPass = hidden || ap.isEncrypted;
  final security =
      ap.isEncrypted ? '🔒 secured' : (hidden ? 'hidden' : 'open');
  var obscure = true; // toggled by the reveal button so typos are checkable
  final go = await showDialog<bool>(
    context: context,
    builder: (ctx) => StatefulBuilder(
      builder: (ctx, setLocal) => AlertDialog(
        title: Text(hidden ? 'Netscan hidden network' : 'Netscan "${ap.ssid}"'),
        content: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text('ch ${ap.channel}  ·  ${ap.rssi} dBm  ·  $security'),
            const SizedBox(height: 12),
            if (hidden) ...[
              TextField(
                controller: ssidCtl,
                autofocus: true,
                decoration: const InputDecoration(labelText: 'Network name (SSID)'),
              ),
              const SizedBox(height: 8),
            ],
            if (showPass)
              TextField(
                controller: passCtl,
                autofocus: !hidden,
                obscureText: obscure,
                decoration: InputDecoration(
                  labelText: hidden ? 'Passphrase (blank = open)' : 'Wi-Fi passphrase',
                  suffixIcon: IconButton(
                    icon: Icon(obscure ? Icons.visibility : Icons.visibility_off),
                    tooltip: obscure ? 'Show passphrase' : 'Hide passphrase',
                    onPressed: () => setLocal(() => obscure = !obscure),
                  ),
                ),
                onSubmitted: (_) => Navigator.pop(ctx, true),
              ),
            const SizedBox(height: 12),
            const Text(
              '⚠️ The BEE leaves the swarm to join this network, then port-scans the LAN. '
              'The passphrase is sent over the bonded (encrypted) BLE link — still, only '
              'scan a network you own.',
              style: TextStyle(fontSize: 11, color: Colors.white54),
            ),
          ],
        ),
        actions: [
          TextButton(
              onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
          FilledButton(
              onPressed: () => Navigator.pop(ctx, true), child: const Text('Scan')),
        ],
      ),
    ),
  );
  if (go != true) return;
  final ssid = ssidCtl.text.trim();
  if (ssid.isEmpty) {
    messenger.showSnackBar(
        const SnackBar(content: Text('Enter the network name (SSID).')));
    return;
  }
  final pass = showPass ? passCtl.text : '';
  // A visible secured AP must have a key; a hidden AP may be open (blank pass allowed).
  if (!hidden && ap.isEncrypted && pass.isEmpty) {
    messenger.showSnackBar(
        const SnackBar(content: Text('Passphrase required for a secured network.')));
    return;
  }
  final ok = await bee.startNetscanOn(ssid, pass);
  messenger.showSnackBar(SnackBar(
    content: Text(ok ? 'Netscan started on "$ssid"…' : 'Failed to start netscan.'),
  ));
}

const _honey = Color(0xFFFFC107);
const _ink = Color(0xFF1A1A1A);

class QueenApp extends StatelessWidget {
  const QueenApp({super.key});
  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'BEE Queen',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        useMaterial3: true,
        colorScheme: ColorScheme.fromSeed(
          seedColor: _honey,
          brightness: Brightness.dark,
        ),
        scaffoldBackgroundColor: _ink,
      ),
      home: const HomeScreen(),
    );
  }
}

class HomeScreen extends StatelessWidget {
  const HomeScreen({super.key});

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: bee,
      builder: (context, _) {
        final connected = bee.link == LinkState.connected;
        return Scaffold(
          appBar: AppBar(
            title: Text(
              connected ? '🐝  ${bee.connectedLabel}' : '🐝 Queen  ·  ${bee.link.name}',
            ),
            backgroundColor: Colors.transparent,
            actions: [
              if (connected && bee.connectedId != null)
                IconButton(
                  icon: const Icon(Icons.edit, size: 20),
                  tooltip: 'Rename BEE',
                  onPressed: () => _renameBee(
                      context, bee.connectedId!, bee.nicknameFor(bee.connectedId!)),
                ),
              if (bee.batteryPct != null)
                Padding(
                  padding: const EdgeInsets.only(right: 12),
                  child: Center(child: Text('🔋 ${bee.batteryPct}%')),
                ),
            ],
          ),
          // NOT const: these read the mutable global `bee`. A const child is
          // canonicalized to one instance, so ListenableBuilder would see
          // identical(old,new) and skip rebuilding it — freezing the body at its
          // first render while the app bar (built inline) keeps updating.
          body: connected ? _Dashboard() : _ScanList(),
          floatingActionButton: connected
              ? FloatingActionButton.extended(
                  onPressed: bee.disconnect,
                  label: const Text('Disconnect'),
                  icon: const Icon(Icons.bluetooth_disabled),
                )
              : FloatingActionButton.extended(
                  backgroundColor: _honey,
                  foregroundColor: _ink,
                  onPressed: bee.link == LinkState.scanning
                      ? bee.stopScan
                      : () => bee.startScan(),
                  label: Text(bee.link == LinkState.scanning ? 'Stop' : 'Scan'),
                  icon: const Icon(Icons.radar),
                ),
        );
      },
    );
  }
}

// ---- pre-connect: list of discovered BEEs -----------------------------------
class _ScanList extends StatelessWidget {
  _ScanList(); // non-const: reads mutable global `bee`, must rebuild on notify
  @override
  Widget build(BuildContext context) {
    if (bee.found.isEmpty) {
      return Center(
        child: Text(
          bee.link == LinkState.scanning
              ? 'Scanning for BEEs…'
              : 'Tap Scan to find BEEs',
          style: const TextStyle(color: Colors.white54),
        ),
      );
    }
    return ListView(
      children: [
        for (final b in bee.found)
          ListTile(
            leading: const Text('🐝', style: TextStyle(fontSize: 24)),
            title: Text(bee.labelFor(b.id, advName: b.advName)),
            subtitle: Text(b.id),
            trailing: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Text('${b.rssi} dBm'),
                IconButton(
                  icon: const Icon(Icons.edit, size: 18),
                  tooltip: 'Rename',
                  onPressed: () => _renameBee(context, b.id, bee.nicknameFor(b.id)),
                ),
              ],
            ),
            onTap: () => bee.connect(b.device, advName: b.advName),
          ),
      ],
    );
  }
}

// ---- connected dashboard ----------------------------------------------------
class _Dashboard extends StatelessWidget {
  _Dashboard(); // non-const: reads mutable global `bee`, must rebuild on notify
  @override
  Widget build(BuildContext context) {
    // Split the merged observation stream into two tabs. BLE = advertising
    // devices; WiFi = everything else in the RF/network domain (APs, STAs,
    // netscan ports, CSI, anomalies). The WiFi tab also hosts the netscan picker.
    final wifi =
        _sorted(bee.observations.where((o) => o.kind != ObsKind.bleDev).toList());
    final ble =
        _sorted(bee.observations.where((o) => o.kind == ObsKind.bleDev).toList());
    return Column(
      children: [
        // Fixed header cards (NOT const: they read bee.vpet / bee.metrics).
        Padding(
          padding: const EdgeInsets.fromLTRB(12, 12, 12, 0),
          child: Column(
            children: [
              _VpetCard(),
              const SizedBox(height: 8),
              _TelemetryCard(),
              const SizedBox(height: 8),
              const _ControlCard(),
              if (bee.netscanStatus != null) ...[
                const SizedBox(height: 8),
                _NetscanStatusCard(),
              ],
            ],
          ),
        ),
        Expanded(
          child: DefaultTabController(
            length: 2,
            child: Column(
              children: [
                TabBar(
                  indicatorColor: _honey,
                  labelColor: _honey,
                  tabs: [
                    Tab(text: '📶 WiFi (${wifi.length})'),
                    Tab(text: '🅱️ BLE (${ble.length})'),
                  ],
                ),
                Expanded(
                  child: TabBarView(
                    children: [
                      _ObsList(wifi, empty: 'No WiFi findings yet.'),
                      _ObsList(ble, empty: 'No BLE devices yet.'),
                    ],
                  ),
                ),
              ],
            ),
          ),
        ),
      ],
    );
  }

  List<Observation> _sorted(List<Observation> o) =>
      o..sort((a, b) => a.kind.index != b.kind.index
          ? a.kind.index - b.kind.index
          : b.rssi.compareTo(a.rssi));
}

// A scrollable list of observations for one tab.
class _ObsList extends StatelessWidget {
  final List<Observation> items;
  final String empty;
  const _ObsList(this.items, {required this.empty});
  @override
  Widget build(BuildContext context) {
    if (items.isEmpty) {
      return Center(
        child: Text(empty, style: const TextStyle(color: Colors.white38)),
      );
    }
    return ListView(
      padding: const EdgeInsets.symmetric(vertical: 4),
      children: [for (final o in items) _ObsTile(o)],
    );
  }
}

// Live netscan run banner: turns the otherwise-invisible connect→scan→result path into
// something the operator can see. Fed by bee.netscanStatus (BEE00105 notifications).
class _NetscanStatusCard extends StatelessWidget {
  _NetscanStatusCard(); // non-const: reads bee.netscanStatus
  @override
  Widget build(BuildContext context) {
    final s = bee.netscanStatus;
    if (s == null) return const SizedBox.shrink();
    final counts = '${s.hosts} host(s), ${s.ports} open port(s)';
    late final Widget leading;
    late final String title;
    late final String subtitle;
    Color? tint;
    switch (s.state) {
      case NetscanState.connecting:
        leading = const SizedBox(
            width: 22, height: 22, child: CircularProgressIndicator(strokeWidth: 2));
        title = 'Joining "${s.ssid}"…';
        subtitle = 'associating + DHCP';
        tint = _honey;
      case NetscanState.scanning:
        leading = const SizedBox(
            width: 22, height: 22, child: CircularProgressIndicator(strokeWidth: 2));
        title = 'Scanning "${s.ssid}"…';
        subtitle = '${s.hasIp ? '${s.ip}  ·  ' : ''}$counts so far';
        tint = _honey;
      case NetscanState.done:
        final aborted = s.reason == NetscanReason.aborted;
        leading = Icon(aborted ? Icons.stop_circle : Icons.check_circle,
            color: aborted ? Colors.orangeAccent : Colors.greenAccent);
        title = 'Scanned "${s.ssid}"${aborted ? ' (stopped early)' : ''}';
        subtitle = s.ports == 0 ? 'no open ports found · ${s.hosts} host(s)' : counts;
        tint = aborted ? Colors.orangeAccent : Colors.greenAccent;
      case NetscanState.failed:
        leading = const Icon(Icons.error_outline, color: Colors.redAccent);
        title = s.ssid.isEmpty ? 'Netscan failed' : 'Couldn\'t scan "${s.ssid}"';
        subtitle = _netscanReasonText(s.reason);
        tint = Colors.redAccent;
      case NetscanState.idle:
        leading = const Icon(Icons.travel_explore);
        title = 'Netscan idle';
        subtitle = '';
    }
    return Card(
      child: ListTile(
        dense: true,
        leading: leading,
        title: Text(title, style: TextStyle(color: tint, fontWeight: FontWeight.w600)),
        subtitle: subtitle.isEmpty ? null : Text(subtitle),
        trailing: s.inProgress
            ? OutlinedButton(
                onPressed: () => bee.sendCommand(BeeCommand.netscanStop),
                child: const Text('Stop'),
              )
            : IconButton(
                icon: const Icon(Icons.close, size: 18),
                tooltip: 'Dismiss',
                onPressed: bee.clearNetscanStatus,
              ),
      ),
    );
  }
}

String _netscanReasonText(NetscanReason r) {
  switch (r) {
    case NetscanReason.noTarget:
      return 'no network selected, and no open AP to auto-join';
    case NetscanReason.noLease:
      return 'radio was busy — try again';
    case NetscanReason.noSta:
      return "couldn't switch the radio to client mode";
    case NetscanReason.join:
      return 'join failed — wrong passphrase, out of range, or no DHCP';
    case NetscanReason.aborted:
      return 'stopped before joining';
    case NetscanReason.disabled:
      return 'netscan is disabled on this BEE (enable it, or use the picker)';
    case NetscanReason.none:
      return '';
  }
}

class _VpetCard extends StatelessWidget {
  _VpetCard(); // non-const: reads bee.vpet
  @override
  Widget build(BuildContext context) {
    final v = bee.vpet;
    return Card(
      child: ListTile(
        leading: Text(_moodEmoji(v?.mood), style: const TextStyle(fontSize: 32)),
        title: Text('Mood: ${v?.mood.name ?? '—'}${v?.stasis == true ? '  (amber)' : ''}'),
        subtitle: v == null
            ? const Text('waiting for vpet stats…')
            : Text('ALERT ${v.alertness}  ·  THREAT ${v.threat}  ·  '
                'COURAGE ${v.courage}  ·  RESONANCE ${v.resonance}'),
        trailing: FilledButton.tonal(onPressed: bee.petBee, child: const Text('Pet')),
      ),
    );
  }

  String _moodEmoji(VpetMood? m) {
    switch (m) {
      case VpetMood.fierce:
        return '😤';
      case VpetMood.agitated:
        return '😠';
      case VpetMood.alert:
        return '👀';
      case VpetMood.curious:
        return '🤔';
      case VpetMood.calm:
        return '😌';
      case VpetMood.dormant:
      case null:
        return '😴';
    }
  }
}

class _TelemetryCard extends StatelessWidget {
  _TelemetryCard(); // non-const: reads bee.metrics / bee.radioStatus
  @override
  Widget build(BuildContext context) {
    final m = bee.metrics;
    final r = bee.radioStatus;
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(12),
        child: Row(
          mainAxisAlignment: MainAxisAlignment.spaceAround,
          children: [
            _stat('uptime', m == null ? '—' : '${m.uptimeS}s'),
            _stat('heap', m == null ? '—' : '${(m.freeHeap / 1024).round()}k'),
            _stat('drops', m == null ? '—' : '${m.busDrops}'),
            _stat('radio ch', r == null ? '—' : '${r.channel}'),
            _stat('crc err', '${bee.chunkCrcErrors}'),
          ],
        ),
      ),
    );
  }

  Widget _stat(String label, String value) => Column(
        children: [
          Text(value, style: const TextStyle(fontSize: 18, fontWeight: FontWeight.bold)),
          Text(label, style: const TextStyle(fontSize: 11, color: Colors.white54)),
        ],
      );
}

class _ControlCard extends StatelessWidget {
  const _ControlCard();
  @override
  Widget build(BuildContext context) {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(12),
        child: Wrap(
          spacing: 8,
          runSpacing: 8,
          children: [
            FilledButton.icon(
              onPressed: () => bee.sendCommand(BeeCommand.netscanStart),
              icon: const Icon(Icons.travel_explore, size: 18),
              label: const Text('Netscan'),
            ),
            OutlinedButton(
              onPressed: () => bee.sendCommand(BeeCommand.netscanStop),
              child: const Text('Stop scan'),
            ),
            FilledButton.icon(
              onPressed: () => bee.sendCommand(BeeCommand.badusbRun),
              icon: const Icon(Icons.keyboard, size: 18),
              label: const Text('BadUSB run'),
            ),
            OutlinedButton(
              onPressed: () => bee.sendCommand(BeeCommand.badusbStop),
              child: const Text('Stop payload'),
            ),
          ],
        ),
      ),
    );
  }
}

class _ObsTile extends StatelessWidget {
  final Observation o;
  const _ObsTile(this.o);
  @override
  Widget build(BuildContext context) {
    // Any WiFi AP is a netscan target: tap it to join + port-scan that network. Hidden
    // APs (no SSID in the beacon) are tappable too — the picker collects the name.
    final named = o.ssid?.isNotEmpty ?? false;
    final tappable = o.kind == ObsKind.wifiAp;
    final title = named
        ? o.ssid!
        : (o.kind == ObsKind.wifiAp ? '‹hidden network›' : o.macString);
    return ListTile(
      dense: true,
      leading: Text(_kindEmoji(o.kind)),
      title: Text(title),
      subtitle: Text(o.toString()),
      trailing: tappable
          ? Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                if (o.rssi != 0) Text('${o.rssi}'),
                const SizedBox(width: 6),
                const Icon(Icons.travel_explore, size: 18, color: _honey),
              ],
            )
          : (o.rssi != 0 ? Text('${o.rssi}') : null),
      onTap: tappable ? () => _netscanPicker(context, o) : null,
    );
  }

  String _kindEmoji(ObsKind k) {
    switch (k) {
      case ObsKind.wifiAp:
        return '📶';
      case ObsKind.wifiSta:
        return '📱';
      case ObsKind.bleDev:
        return '🅱️';
      case ObsKind.port:
        return '🔌';
      case ObsKind.csiEvent:
        return '🌊';
      case ObsKind.anomaly:
        return '⚠️';
    }
  }
}
