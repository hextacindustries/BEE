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
    return ListView(
      padding: const EdgeInsets.all(12),
      children: [
        // NOT const: they read bee.vpet / bee.metrics and must rebuild on notify.
        _VpetCard(),
        const SizedBox(height: 8),
        _TelemetryCard(),
        const SizedBox(height: 8),
        const _ControlCard(),
        const SizedBox(height: 8),
        _SectionHeader('Observations (${bee.observations.length})'),
        for (final o in _sorted(bee.observations)) _ObsTile(o),
        if (bee.observations.isEmpty)
          const Padding(
            padding: EdgeInsets.all(16),
            child: Text('No scan data yet.', style: TextStyle(color: Colors.white38)),
          ),
      ],
    );
  }

  List<Observation> _sorted(List<Observation> o) =>
      o..sort((a, b) => a.kind.index != b.kind.index
          ? a.kind.index - b.kind.index
          : b.rssi.compareTo(a.rssi));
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
    return ListTile(
      dense: true,
      leading: Text(_kindEmoji(o.kind)),
      title: Text(o.kind == ObsKind.wifiAp && (o.ssid?.isNotEmpty ?? false)
          ? o.ssid!
          : o.macString),
      subtitle: Text(o.toString()),
      trailing: o.rssi != 0 ? Text('${o.rssi}') : null,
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

class _SectionHeader extends StatelessWidget {
  final String text;
  const _SectionHeader(this.text);
  @override
  Widget build(BuildContext context) => Padding(
        padding: const EdgeInsets.fromLTRB(4, 12, 4, 4),
        child: Text(text,
            style: const TextStyle(
                fontWeight: FontWeight.bold, color: _honey, letterSpacing: 0.5)),
      );
}
