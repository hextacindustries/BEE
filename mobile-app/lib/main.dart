// PROJECT BEE — Queen Bee controller. Entry point + connected shell (HIVE / SWARM / NETWORK).
// One BleService instance drives everything; the UI is ListenableBuilder over it.
//
// The private widgets below read the mutable global `bee` directly, so they must
// NOT be const: a const child is canonicalized to a single instance and the parent
// ListenableBuilder's rebuild would short-circuit on identical(old,new), freezing
// the subtree. We deliberately forgo const here and silence the const-preference
// lints for this file. (A later refactor could pass state down as params or give
// each card its own ListenableBuilder, restoring const.)
// ignore_for_file: prefer_const_constructors_in_immutables, prefer_const_constructors
import 'dart:async';
import 'dart:math' as math;
import 'dart:typed_data';
import 'package:flutter/material.dart';
import 'package:qr_flutter/qr_flutter.dart';
import 'package:mobile_scanner/mobile_scanner.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'services/ble_service.dart';
import 'services/shadow_alerts.dart';
import 'protocol/wire.dart';
import 'protocol/msg.dart';
import 'models/observation.dart';
import 'screens/shadow_screen.dart';
import 'feature_flags.dart';
import 'theme/bee_theme.dart';
import 'queen_mood.dart';

// Phone-local prefs key for the SETTINGS "DISCREET ALERTS" toggle. Read at startup (below) and
// written in _SettingsScreenState so the operator's chosen posture survives an app restart
// instead of silently resetting to "loud" — see _SettingsScreenState's discreet-alerts row.
const _kDiscreetAlertsPref = 'discreet_alerts';

/// Restores the operator's saved discreet-alerts posture from `shared_preferences` into
/// [ShadowAlerts.instance.discreet]. Factored out of [main] so this startup-restore path has a
/// test seam: absent this, a refactor that reorders the awaits in `main()` or drops the prefs
/// read entirely would still compile, analyze clean, and pass the whole suite with zero signal
/// — silently reverting a fresh launch to loud alerts, the exact failure mode this posture
/// exists to avoid.
Future<void> restoreDiscreetPreference() async {
  final prefs = await SharedPreferences.getInstance();
  ShadowAlerts.instance.discreet = prefs.getBool(_kDiscreetAlertsPref) ?? false;
}

void main() async {
  WidgetsFlutterBinding.ensureInitialized();
  // Creates the 'bee_shadow' notification channel and requests POST_NOTIFICATIONS up front —
  // without this, onShadow's _notificationsPermitted stays defaulted to true and every real
  // shadow hit attempts show() against a channel that was never created. A failure here (e.g.
  // permission denied, or a platform quirk) must never stop the app from starting, so it's
  // fire-and-forget: onShadow already degrades to haptic-only if notifications aren't usable.
  // CYT ROLLBACK (DEFCON): the shadow notification channel + POST_NOTIFICATIONS prompt only
  // exist to serve shadow alerts, which are hidden. The foreground service is independent
  // (BleService starts it directly) and is unaffected.
  if (kShadowEnabled) {
    unawaited(ShadowAlerts.instance.init().catchError((_) {}));
  }
  // Restore the discreet-alerts posture *before* runApp so the SETTINGS switch (and every real
  // shadow hit) reflects the operator's saved choice from the first frame, not the loud default.
  await restoreDiscreetPreference();
  runApp(const QueenApp());
  bee.loadNicknames(); // restore phone-local BEE names ({remoteId -> nickname})
  bee.loadFriends(); // restore paired-peer cache (nicknames + keys) for directed messaging
}

final bee = BleService();

// ---- palette (mockup: JetBrains-Mono terminal look) -------------------------
const _bg = Color(0xFF0A0B08);
const _amber = Color(0xFFF0B90B);
const _text = Color(0xFFE9E6D6);
const _muted = Color(0xFF6B7263);
const _dim = Color(0xFF8A6A1F);
const _panel = Color(0xFF12140D);
const _panelDark = Color(0xFF0D0F09);
const _border = Color(0xFF262A1C);
const _green = Color(0xFF7EE787);
const _orange = Color(0xFFFF9F5B);
const _blue = Color(0xFF8EC7FF);
const _red = Color(0xFFFF6B6B);
const _slate = Color(0xFF7A8296);
const _ink = _bg; // FAB foreground on the amber "Scan" button

// Mood → colour + label. The 6 firmware moods map 1:1; no averaging, no fiction.
({Color color, String label}) _moodInfo(VpetMood? m) {
  switch (m) {
    case VpetMood.fierce:
      return (color: _red, label: 'FIERCE');
    case VpetMood.agitated:
      return (color: _orange, label: 'AGITATED');
    case VpetMood.alert:
      return (color: _amber, label: 'ALERT');
    case VpetMood.curious:
      return (color: _blue, label: 'CURIOUS');
    case VpetMood.calm:
      return (color: _green, label: 'CALM');
    case VpetMood.dormant:
    case null:
      return (color: _slate, label: 'DORMANT');
  }
}

// ---- rename dialog ----------------------------------------------------------
// Renaming the CONNECTED BEE writes a hardware name (CMD_SET_NAME): persisted on the BEE,
// advertised, and gossiped swarm-wide (≤20 bytes). Renaming any other (offline) BEE only sets a
// phone-local nickname. Clearing removes the local nickname; it does not blank a hardware name.
Future<void> _renameBee(BuildContext context, String id, String? current) async {
  final isConnected = id == bee.connectedId;
  final controller = TextEditingController(text: current ?? '');
  final result = await showDialog<String>(
    context: context,
    builder: (ctx) => AlertDialog(
      title: const Text('Rename BEE'),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          TextField(
            controller: controller,
            autofocus: true,
            maxLength: 20,
            decoration: const InputDecoration(hintText: 'e.g. Hive Alpha'),
            onSubmitted: (v) => Navigator.pop(ctx, v),
          ),
          Text(
            isConnected
                ? 'Names this BEE for the whole swarm (stored on the device).'
                : 'Sets a name on this phone only (BEE not connected).',
            style: Theme.of(ctx).textTheme.bodySmall,
          ),
        ],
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
  if (result == null) return;
  final trimmed = result.trim();
  if (isConnected && trimmed.isNotEmpty) {
    try {
      await bee.setName(trimmed); // hardware name (also mirrors into the local store)
    } catch (e) {
      await bee.setNickname(id, result); // hardware write failed → keep a local nickname
    }
  } else {
    await bee.setNickname(id, result);
  }
}

// ---- release (unclaim) confirmation -----------------------------------------
// Releasing unbonds the BEE at the hardware level: it reverts to UNCLAIMED (advertises
// BEE-<code>), drops its bond, and can be reclaimed by anyone with the code. Irreversible from
// the app once done, hence the confirm.
Future<void> _confirmRelease(BuildContext context) async {
  final ok = await showDialog<bool>(
    context: context,
    builder: (ctx) => AlertDialog(
      title: const Text('Release this BEE?'),
      content: const Text(
          'It reverts to UNCLAIMED (BEE-<code>) and unbonds from this phone. '
          'Anyone with the code can then claim it. You can re-claim it yourself the same way.'),
      actions: [
        TextButton(onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
        FilledButton(
            style: FilledButton.styleFrom(backgroundColor: _red),
            onPressed: () => Navigator.pop(ctx, true),
            child: const Text('Release')),
      ],
    ),
  );
  if (ok == true) await bee.releaseBee();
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
  // Prefill the passphrase from this session's cache so re-scanning a named AP doesn't
  // re-prompt. Hidden APs have no SSID yet, so there's nothing to look up until it's typed.
  final passCtl =
      TextEditingController(text: named ? (bee.netscanPassFor(ap.ssid!) ?? '') : '');
  final showPass = hidden || ap.isEncrypted;
  final security = ap.isEncrypted ? '🔒 secured' : (hidden ? 'hidden' : 'open');
  var obscure = true;
  var preset = ScanPreset.full;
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
            const SizedBox(height: 14),
            DropdownButtonFormField<ScanPreset>(
              initialValue: preset,
              isExpanded: true,
              decoration: const InputDecoration(labelText: 'Scan type'),
              items: [
                for (final p in ScanPreset.values)
                  DropdownMenuItem(value: p, child: Text(p.label)),
              ],
              onChanged: (p) => setLocal(() => preset = p ?? ScanPreset.full),
            ),
            const SizedBox(height: 6),
            Text(preset.blurb,
                style: const TextStyle(fontSize: 10.5, color: Colors.white38)),
            const SizedBox(height: 12),
            const Text(
              '⚠️ The BEE joins this network to scan it. Only scan a network you own.',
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
  if (!hidden && ap.isEncrypted && pass.isEmpty) {
    messenger.showSnackBar(
        const SnackBar(content: Text('Passphrase required for a secured network.')));
    return;
  }
  bee.rememberNetscanPass(ssid, pass); // prefill this SSID next time (session only)
  final ok = await bee.startNetscanOn(ssid, pass, preset: preset);
  messenger.showSnackBar(SnackBar(
    content: Text(ok
        ? '${preset.label} started on "$ssid"…'
        : 'Failed to start netscan.'),
  ));
}

// The global theme selection (palette / softness / backdrop density). Mirrors the
// global `bee` model pattern; see lib/theme/bee_theme.dart. The HIVE screen + shared
// chrome read it; other tabs migrate to it in a later pass.
final beeTheme = BeeThemeController();

class QueenApp extends StatelessWidget {
  const QueenApp({super.key});
  @override
  Widget build(BuildContext context) {
    // Rebuild the whole MaterialApp when the palette changes so the seeded
    // ColorScheme (Material buttons/dialogs) tracks the active accent too.
    return BeeTheme(
      controller: beeTheme,
      child: ListenableBuilder(
        listenable: beeTheme,
        builder: (context, _) {
          final p = beeTheme.palette;
          final scheme = ColorScheme.fromSeed(
            seedColor: p.accent,
            brightness: Brightness.dark,
          ).copyWith(surface: p.bg);
          return MaterialApp(
            title: 'BEE Queen',
            debugShowCheckedModeBanner: false,
            theme: ThemeData(
              useMaterial3: true,
              colorScheme: scheme,
              // Transparent so the app-wide backdrop (see builder) shows through
              // every route; panels/cards keep their own opaque fills.
              scaffoldBackgroundColor: Colors.transparent,
              fontFamily: 'JetBrainsMono',
            ),
            builder: (context, child) =>
                _AppBackground(child: child ?? const SizedBox()),
            home: const HomeScreen(),
          );
        },
      ),
    );
  }
}

// App-wide honeycomb backdrop (comp: the two fixed layers behind every screen).
// Base palette fill, then background.png at the selected density, then a vertical
// scrim (top → 42% → bottom) that keeps text legible while the comb reads through.
class _AppBackground extends StatelessWidget {
  const _AppBackground({required this.child});
  final Widget child;
  @override
  Widget build(BuildContext context) {
    final t = BeeTheme.of(context);
    final p = t.palette;
    return DecoratedBox(
      decoration: BoxDecoration(color: p.bg),
      child: Stack(
        fit: StackFit.expand,
        children: [
          Opacity(
            opacity: t.combOpacity,
            child: Image.asset('assets/background.png',
                fit: BoxFit.cover, filterQuality: FilterQuality.medium),
          ),
          DecoratedBox(
            decoration: BoxDecoration(
              gradient: LinearGradient(
                begin: Alignment.topCenter,
                end: Alignment.bottomCenter,
                colors: [p.scrimTop, p.scrimMid, p.scrimBot],
                stops: const [0.0, 0.42, 1.0],
              ),
            ),
          ),
          child,
        ],
      ),
    );
  }
}

class HomeScreen extends StatelessWidget {
  const HomeScreen({super.key});
  @override
  Widget build(BuildContext context) {
    // The shell is always the home now — HIVE (the Queen) is visible with or without a linked
    // BEE. Picking/scanning happens in the HIVE lower panel (_BeePickerPanel), not a lockout page.
    return ListenableBuilder(listenable: bee, builder: (context, _) => _ConnectedShell());
  }
}

// ---- BEE picker: the lower-half panel on HIVE when no BEE is linked ----------
// Auto-scans while disconnected; lists discovered BEEs (tap to connect). Themed for the HIVE
// backdrop rather than the plain Material list the old pre-connect page used.
class _BeePickerPanel extends StatelessWidget {
  _BeePickerPanel();
  @override
  Widget build(BuildContext context) {
    final scanning = bee.link == LinkState.scanning;
    final connecting = bee.link == LinkState.connecting;
    return Container(
      decoration: const BoxDecoration(
        color: _panelDark,
        border: Border(top: BorderSide(color: _border)),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 12, 10, 6),
            child: Row(
              children: [
                const Text('SELECT A BEE',
                    style: TextStyle(
                        fontSize: 10.5, letterSpacing: 1.5, color: _muted)),
                const SizedBox(width: 8),
                if (scanning)
                  const SizedBox(
                      width: 11,
                      height: 11,
                      child: CircularProgressIndicator(strokeWidth: 1.6, color: _amber)),
                const Spacer(),
                if (!connecting)
                  TextButton.icon(
                    onPressed: scanning ? bee.stopScan : () => bee.startScan(),
                    icon: Icon(scanning ? Icons.stop : Icons.radar, size: 16, color: _amber),
                    label: Text(scanning ? 'Stop' : 'Scan',
                        style: const TextStyle(color: _amber, fontSize: 12)),
                  ),
              ],
            ),
          ),
          if (!connecting && bee.lastConnectError == 'claimed')
            Container(
              margin: const EdgeInsets.fromLTRB(16, 0, 16, 8),
              padding: const EdgeInsets.all(10),
              decoration: BoxDecoration(
                color: _red.withValues(alpha: 0.12),
                border: Border.all(color: _red.withValues(alpha: 0.5)),
                borderRadius: BorderRadius.circular(8),
              ),
              child: Row(
                children: [
                  const Icon(Icons.lock, size: 16, color: _red),
                  const SizedBox(width: 8),
                  const Expanded(
                    child: Text(
                      'That BEE is claimed by another device. Release it there, or use the '
                      'microSD /RELEASE recovery.',
                      style: TextStyle(color: _text, fontSize: 11.5),
                    ),
                  ),
                  GestureDetector(
                    onTap: bee.clearConnectError,
                    child: const Icon(Icons.close, size: 15, color: _muted),
                  ),
                ],
              ),
            ),
          Expanded(
            child: connecting
                ? Center(
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        const SizedBox(
                            width: 26,
                            height: 26,
                            child: CircularProgressIndicator(
                                strokeWidth: 2.2, color: _amber)),
                        const SizedBox(height: 14),
                        Text('Connecting to ${bee.connectedLabel}…',
                            style: const TextStyle(color: _text, fontSize: 13)),
                        const SizedBox(height: 4),
                        const Text('bonding on first connect can take a few seconds',
                            style: TextStyle(color: _muted, fontSize: 10.5)),
                      ],
                    ),
                  )
                : bee.found.isEmpty
                    ? Center(
                        child: Text(
                          scanning ? 'Scanning for BEEs…' : 'No BEEs found — tap Scan',
                          style: const TextStyle(color: _muted, fontSize: 12),
                        ),
                      )
                    : ListView(
                        padding: const EdgeInsets.only(bottom: 8),
                        children: [
                          for (final b in bee.found)
                            ListTile(
                              leading: const Icon(Icons.hexagon_outlined,
                                  color: _amber, size: 22),
                              title: Text(bee.labelFor(b.id, advName: b.advName),
                                  style: const TextStyle(color: _text, fontSize: 13)),
                              subtitle: Text(b.id,
                                  style: const TextStyle(color: _muted, fontSize: 10.5)),
                              trailing: Row(
                                mainAxisSize: MainAxisSize.min,
                                children: [
                                  Text('${b.rssi} dBm',
                                      style: const TextStyle(color: _muted, fontSize: 11)),
                                  IconButton(
                                    icon: const Icon(Icons.edit, size: 16, color: _dim),
                                    tooltip: 'Rename',
                                    onPressed: () =>
                                        _renameBee(context, b.id, bee.nicknameFor(b.id)),
                                  ),
                                ],
                              ),
                              onTap: () => bee.connect(b.device, advName: b.advName),
                            ),
                        ],
                      ),
          ),
        ],
      ),
    );
  }
}

// ---- connected shell: 5-tab bottom nav + toast ------------------------------
// HIVE / SWARM / NETWORK are live; CHAT / SETTINGS flash "MODULE OFFLINE" (not yet built).
class _ConnectedShell extends StatefulWidget {
  _ConnectedShell();
  @override
  State<_ConnectedShell> createState() => _ConnectedShellState();
}

class _ConnectedShellState extends State<_ConnectedShell> {
  int _tab = 0; // 0 HIVE · 1 SWARM · 2 NETWORK
  String? _toast;
  Timer? _toastTimer;

  void _flashToast(String msg) {
    _toastTimer?.cancel();
    setState(() => _toast = msg);
    _toastTimer = Timer(const Duration(milliseconds: 2200),
        () => mounted ? setState(() => _toast = null) : null);
  }

  @override
  void dispose() {
    _toastTimer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    // Without a linked BEE only HIVE (0) + SETTINGS (5) are meaningful; the recon/offensive/chat
    // tabs need a live device, so they grey out. If we were on one and the BEE dropped, fall back
    // to HIVE rather than render an empty tab.
    final connected = bee.link == LinkState.connected;
    final tab = (!connected && _tab != 0 && _tab != 5) ? 0 : _tab;
    final body = switch (tab) {
      0 => _HiveScreen(onOpenTasks: () => setState(() => _tab = 2)),
      1 => _SwarmScreen(),
      3 => const ShadowScreen(),
      4 => _ChatScreen(),
      5 => _SettingsScreen(),
      _ => _NetworkScreen(),
    };
    return Scaffold(
      backgroundColor: Colors.transparent,
      body: SafeArea(
        child: Stack(
          children: [
            Positioned.fill(bottom: 58, child: body),
            if (_toast != null)
              Positioned(
                left: 0,
                right: 0,
                bottom: 70,
                child: Center(child: _Toast(_toast!)),
              ),
            Positioned(
              left: 0,
              right: 0,
              bottom: 0,
              child: _BottomNav(
                index: tab,
                connected: connected,
                onLive: (i) => setState(() => _tab = i),
                onOffline: () => _flashToast('CONNECT A BEE FIRST'),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _Toast extends StatelessWidget {
  final String msg;
  const _Toast(this.msg);
  @override
  Widget build(BuildContext context) {
    return Container(
      decoration: BoxDecoration(
        color: const Color(0xFF171A10),
        border: Border.all(color: const Color(0xFF3A3218)),
        borderRadius: BorderRadius.circular(20),
        boxShadow: const [BoxShadow(color: Colors.black45, blurRadius: 24, offset: Offset(0, 8))],
      ),
      padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 9),
      child: Text(msg,
          style: const TextStyle(
              color: _amber, fontSize: 10.5, letterSpacing: 0.5)),
    );
  }
}

// Bottom-nav entries for the current build. SHADOW appears only when the shadow feature is
// enabled (kShadowEnabled); it is hidden for the DEFCON launch build. The remaining entries
// keep their original fixed indices so the body switch and re-enabling stay stable.
List<({String label, int index, bool needsLink})> bottomNavItems() => [
      (label: 'HIVE', index: 0, needsLink: false),
      (label: 'SWARM', index: 1, needsLink: true),
      (label: 'RECON', index: 2, needsLink: true),
      if (kShadowEnabled) (label: 'SHADOW', index: 3, needsLink: true),
      (label: 'CHAT', index: 4, needsLink: true),
      (label: 'SETTINGS', index: 5, needsLink: false),
    ];

class _BottomNav extends StatelessWidget {
  final int index;
  final bool connected;
  final void Function(int) onLive;
  final VoidCallback onOffline;
  const _BottomNav(
      {required this.index,
      required this.connected,
      required this.onLive,
      required this.onOffline});

  @override
  Widget build(BuildContext context) {
    final p = BeeTheme.of(context).palette;
    Widget item(String label, int i, {bool live = true}) {
      final active = live && i == index;
      final color = active ? p.accent : p.muted;
      return Expanded(
        child: InkWell(
          onTap: live ? () => onLive(i) : onOffline,
          child: Opacity(
            opacity: live ? 1 : 0.4,
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              children: [
                Container(
                    width: 6,
                    height: 6,
                    decoration: BoxDecoration(
                        color: color, borderRadius: BorderRadius.circular(2))),
                const SizedBox(height: 3),
                Text(label,
                    style: TextStyle(
                        fontSize: 8.5, letterSpacing: 0.5, color: color)),
              ],
            ),
          ),
        ),
      );
    }

    return Container(
      height: 58,
      decoration: BoxDecoration(
        color: p.navBg,
        border: Border(top: BorderSide(color: p.border)),
      ),
      child: Row(
        children: [
          for (final e in bottomNavItems())
            item(e.label, e.index, live: e.needsLink ? connected : true),
        ],
      ),
    );
  }
}

// A small "N LINKED / SOLO" pill with a pulsing dot — real peer count from the mesh.
class _LinkedPill extends StatelessWidget {
  _LinkedPill();
  @override
  Widget build(BuildContext context) {
    final p = BeeTheme.of(context).palette;
    final n = bee.peers.length;
    return Container(
      decoration: BoxDecoration(
        color: Colors.black.withValues(alpha: 0.35),
        border: Border.all(color: p.border),
        borderRadius: BorderRadius.circular(20),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 6),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Container(
              width: 7,
              height: 7,
              decoration: BoxDecoration(
                  color: n > 0 ? p.green : p.muted, shape: BoxShape.circle)),
          const SizedBox(width: 6),
          Text(n > 0 ? '$n LINKED' : 'SOLO',
              style: TextStyle(
                  fontSize: 10, letterSpacing: 0.5, color: p.text)),
        ],
      ),
    );
  }
}

// Shared screen header: title (tap to rename this BEE), subtitle, trailing pill + disconnect.
Widget _screenHeader(BuildContext context,
    {required String title, required String subtitle, bool renamable = false}) {
  final p = BeeTheme.of(context).palette;
  return Row(
    crossAxisAlignment: CrossAxisAlignment.start,
    children: [
      Expanded(
        child: GestureDetector(
          onTap: renamable && bee.connectedId != null
              ? () => _renameBee(
                  context, bee.connectedId!, bee.nicknameFor(bee.connectedId!))
              : null,
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(title,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                      fontSize: 18,
                      fontWeight: FontWeight.w800,
                      letterSpacing: 1,
                      color: p.accent)),
              const SizedBox(height: 2),
              Text(subtitle,
                  style: TextStyle(
                      fontSize: 9.5, letterSpacing: 1.5, color: p.dim)),
            ],
          ),
        ),
      ),
      const SizedBox(width: 8),
      _LinkedPill(),
      IconButton(
        icon: const Icon(Icons.bluetooth_disabled, size: 18),
        color: p.muted,
        tooltip: 'Disconnect',
        onPressed: bee.disconnect,
      ),
    ],
  );
}

// ---- HIVE screen ------------------------------------------------------------
// The phone IS the Queen: her avatar sits at the centre. The BLE-linked BEE is a
// bright foreground node close to her; mesh-only peers (heard via gossip) drift in
// the dimmer background. Stats / mood / "why" below describe the linked BEE.
class _HiveScreen extends StatefulWidget {
  // Tapping the linked BEE opens its tasks page (the NETWORK tab: scans + control).
  final VoidCallback onOpenTasks;
  _HiveScreen({required this.onOpenTasks});
  @override
  State<_HiveScreen> createState() => _HiveScreenState();
}

class _HiveScreenState extends State<_HiveScreen>
    with TickerProviderStateMixin {
  late final AnimationController _pulse =
      AnimationController(vsync: this, duration: const Duration(seconds: 2))
        ..repeat(reverse: true);
  // gentle idle bob for the Queen (comp: beeBob)
  late final AnimationController _bob = AnimationController(
      vsync: this, duration: const Duration(milliseconds: 3600))
    ..repeat(reverse: true);
  // a second, slightly faster bob for the linked BEE + peers, so they float on
  // their own rhythm instead of moving in lockstep with the Queen
  late final AnimationController _bob2 = AnimationController(
      vsync: this, duration: const Duration(milliseconds: 2700))
    ..repeat(reverse: true);
  // one-shot heart burst + bounce when the Queen is petted (happy only)
  late final AnimationController _heart =
      AnimationController(vsync: this, duration: const Duration(milliseconds: 650));

  // Her expression is derived app-side from petting + network events (see
  // queen_mood.dart) — not the firmware vpet mood.
  final QueenMoodTracker _mood = QueenMoodTracker();

  // Petting is purely expressive now: happy on a pet, angry if you overdo it
  // (the tracker ignores pets while she's sulking). No server-side Bond bump.
  void _pet() {
    final r = _mood.pet(DateTime.now());
    if (r == PetResult.happy) _heart.forward(from: 0);
    setState(() {}); // reflect the pose change immediately
  }

  // A stable per-observation identity ("kind:mac") for spotting new devices.
  String _obsKey(Observation o) => '${o.kind.index}:${o.mac.join(",")}';

  // Which discovery caption a new observation earns: APs are "networks",
  // BLE/Wi-Fi clients are "devices"; ports/CSI/shadow/anomaly don't blip here
  // (anomalies drive the separate held-threat pose).
  DiscoveryKind? _discoveryKind(ObsKind kind) {
    switch (kind) {
      case ObsKind.wifiAp:
        return DiscoveryKind.network;
      case ObsKind.wifiSta:
      case ObsKind.bleDev:
        return DiscoveryKind.device;
      case ObsKind.port:
      case ObsKind.csiEvent:
      case ObsKind.anomaly:
      case ObsKind.shadow:
        return null;
    }
  }

  // A signature over the current threats that changes when an anomaly appears
  // or intensifies — drives the held "thinking" pose.
  int _anomalySignature() {
    var sig = 0;
    for (final o in bee.observations) {
      if (o.kind != ObsKind.anomaly) continue;
      sig = sig * 31 + o.mac.fold<int>(7, (a, b) => a * 31 + b);
      sig = sig * 31 + o.flags + (o.anomSources ?? 0) * 17;
    }
    return sig;
  }

  // Warm the image cache for every pose once, so the first swap to a given
  // expression is instant (no decode-gap blank). gaplessPlayback on the Image
  // holds the prior frame; precaching removes the gap entirely.
  bool _posesCached = false;
  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (_posesCached) return;
    _posesCached = true;
    for (final pose in QueenPose.values) {
      precacheImage(AssetImage(queenPoseAsset(pose)), context);
    }
  }

  @override
  void dispose() {
    _pulse.dispose();
    _bob.dispose();
    _bob2.dispose();
    _heart.dispose();
    super.dispose();
  }

  bool _scanKick = false; // one auto-scan per disconnected session (reset on connect)

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: bee,
      builder: (context, _) {
        final connected = bee.link == LinkState.connected;
        // No BEE in audience → keep a scan running so the picker populates without a tap. Kick
        // once per disconnected session; the panel's Scan/Stop button covers manual re-scans.
        if (!connected) {
          if (bee.link != LinkState.scanning &&
              bee.link != LinkState.connecting &&
              !_scanKick) {
            _scanKick = true;
            WidgetsBinding.instance.addPostFrameCallback((_) {
              if (mounted &&
                  bee.link != LinkState.connected &&
                  bee.link != LinkState.scanning &&
                  bee.link != LinkState.connecting) {
                bee.startScan().catchError((_) {}); // a scan failure shouldn't bubble
              }
            });
          }
        } else {
          _scanKick = false;
        }
        // Feed the mood tracker the live network picture (threats + new devices).
        if (connected) {
          _mood.observe(
            obsKeys: bee.observations.map(_obsKey).toSet(),
            anomalySignature: _anomalySignature(),
            now: DateTime.now(),
            // key is "kind.index:mac" — recover the kind to caption it
            classify: (key) => _discoveryKind(
                ObsKind.values[int.parse(key.split(':').first)]),
          );
        }
        // Transparent over the app-wide honeycomb backdrop (see _AppBackground).
        return connected
            ? _connectedColumn(context)
            : _disconnectedColumn(context);
      },
    );
  }

  // Connected HIVE: header · the Queen hero (mood-driven pose, bob + pet-heart,
  // linked BEE + mesh peers beneath her) · a short state caption. No stats.
  Widget _connectedColumn(BuildContext context) {
    final p = BeeTheme.of(context).palette;
    final peers = bee.peers;
    return Column(
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(16, 14, 8, 0),
          child: _screenHeader(context,
              title: 'HIVE',
              subtitle: peers.isEmpty
                  ? 'QUEEN + SOLO LINK'
                  : 'QUEEN + ${peers.length} IN SWARM',
              renamable: false),
        ),
        // Queen + linked BEE centered in the space under the header; scrolls
        // only if the group ever outgrows the viewport (short screens / peers).
        Expanded(
          child: LayoutBuilder(
            builder: (context, constraints) => SingleChildScrollView(
              padding: const EdgeInsets.symmetric(vertical: 16),
              child: ConstrainedBox(
                // -172 (vs the 32 of vertical padding) centers the group then
                // nudges it up ~70px, as requested.
                constraints:
                    BoxConstraints(minHeight: constraints.maxHeight - 172),
                child: Column(
                  mainAxisAlignment: MainAxisAlignment.center,
                  children: [
                    // Recomputed each frame so timed moods (happy / angry /
                    // discovery blip) decay smoothly. One AnimatedBuilder
                    // drives pulse+bob+heart.
                    AnimatedBuilder(
                      animation:
                          Listenable.merge([_pulse, _bob, _bob2, _heart]),
                      builder: (context, _) {
                        final s =
                            _mood.stateAt(DateTime.now(), connected: true);
                        return Column(
                          children: [
                            _queenHero(p, s.pose, peers),
                            const SizedBox(height: 10),
                            Text(queenCaption(s.pose, s.reason),
                                textAlign: TextAlign.center,
                                style: TextStyle(
                                    fontSize: 13,
                                    letterSpacing: 0.5,
                                    color: _captionColor(p, s.pose))),
                          ],
                        );
                      },
                    ),
                  ],
                ),
              ),
            ),
          ),
        ),
      ],
    );
  }

  // Her caption + halo pick up a light state tint.
  Color _captionColor(BeePalette p, QueenPose pose) {
    switch (pose) {
      case QueenPose.happy:
        return p.orange;
      case QueenPose.angry:
        return p.red;
      case QueenPose.thinking:
        return p.accent;
      case QueenPose.sleepy:
        return p.slate;
      case QueenPose.neutral:
        return p.muted;
    }
  }

  Color _haloColor(BeePalette p, QueenPose pose) {
    switch (pose) {
      case QueenPose.happy:
        return p.orange;
      case QueenPose.angry:
        return p.red;
      case QueenPose.sleepy:
        return p.slate;
      case QueenPose.thinking:
      case QueenPose.neutral:
        return p.accent;
    }
  }

  // The Queen hero + her linked BEE + drifting mesh peers, all bobbing gently.
  Widget _queenHero(BeePalette p, QueenPose pose, List<PeerState> peers) {
    final pulse = _pulse.value; // 0..1 reversing
    final bob = _bob.value; // 0..1 reversing — the Queen
    final bob2 = _bob2.value; // 0..1 reversing, own rhythm — linked BEE + peers
    final heart = _heart.value; // 0..1 one-shot
    final haloBase = _haloColor(p, pose);
    final petBounce = 1.0 + 0.06 * math.sin(math.pi * heart.clamp(0.0, 1.0));

    final queen = GestureDetector(
      onTap: _pet,
      child: Transform.scale(
        scale: petBounce,
        child: SizedBox(
          width: 365,
          height: 382,
          child: Stack(
            clipBehavior: Clip.none,
            alignment: Alignment.bottomCenter,
            children: [
              // pulsing halo
              Positioned(
                bottom: 26,
                child: Opacity(
                  opacity: 0.55 + 0.40 * pulse,
                  child: Transform.scale(
                    scale: 0.92 + 0.16 * pulse,
                    child: Container(
                      width: 319,
                      height: 319,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        gradient: RadialGradient(
                          colors: [
                            haloBase.withValues(alpha: 0.30),
                            Colors.transparent,
                          ],
                          stops: const [0.0, 0.68],
                        ),
                      ),
                    ),
                  ),
                ),
              ),
              // the Queen, bobbing
              Transform.translate(
                offset: Offset(0, -7 * bob),
                child: Image.asset(queenPoseAsset(pose),
                    height: 360,
                    gaplessPlayback: true,
                    filterQuality: FilterQuality.medium,
                    fit: BoxFit.contain),
              ),
              // pet heart: rises + fades above her
              if (heart > 0 && heart < 1)
                Positioned(
                  top: -6 - 72 * heart,
                  child: Opacity(
                    opacity: (1 - heart).clamp(0.0, 1.0),
                    child: Text('♥',
                        style: TextStyle(fontSize: 40, color: p.orange)),
                  ),
                ),
            ],
          ),
        ),
      ),
    );

    // linked BEE node — bright, accent halo, taps through to RECON (scans + control)
    final linked = GestureDetector(
      onTap: widget.onOpenTasks,
      behavior: HitTestBehavior.opaque,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Transform.translate(
            offset: Offset(0, -5 * bob2),
            child: _beeNode(size: 54, mood: p.accent, glow: 18),
          ),
          const SizedBox(height: 4),
          Text('tap · scans + control',
              style: TextStyle(
                  fontSize: 8, letterSpacing: 0.5, color: p.muted)),
        ],
      ),
    );

    // mesh-only peers, drifting in a row, faded by how long since last heard
    final peerNodes = <Widget>[];
    for (var i = 0; i < peers.length && i < 6; i++) {
      final peer = peers[i];
      final age = peer.ageSeconds;
      final op =
          age <= 12 ? 1.0 : (1.0 - (age - 12) / 23 * 0.85).clamp(0.15, 1.0);
      final pm = _moodInfo(peer.vpet?.mood);
      // alternate the two rhythms so neighbours don't drift in unison
      final pbob = i.isEven ? bob2 : bob;
      peerNodes.add(Opacity(
        opacity: op.toDouble(),
        child: Transform.translate(
          offset: Offset(0, -4 * pbob),
          child: _beeNode(size: 26, mood: p.mood(pm.label), glow: 5),
        ),
      ));
    }

    return Column(
      children: [
        const SizedBox(height: 8),
        queen,
        GestureDetector(
          onTap: bee.connectedId != null
              ? () => _renameBee(
                  context, bee.connectedId!, bee.nicknameFor(bee.connectedId!))
              : null,
          child: Text(bee.connectedLabel,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                  fontSize: 12,
                  fontWeight: FontWeight.w800,
                  letterSpacing: 1,
                  color: p.accent)),
        ),
        const SizedBox(height: 12),
        linked,
        if (peerNodes.isNotEmpty) ...[
          const SizedBox(height: 18),
          Row(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              for (var i = 0; i < peerNodes.length; i++) ...[
                if (i > 0) const SizedBox(width: 20),
                peerNodes[i],
              ],
            ],
          ),
        ],
      ],
    );
  }

  // No BEE linked: the Queen alone on top, the auto-scanning picker filling the lower half.
  Widget _disconnectedColumn(BuildContext context) {
    return Column(
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(16, 12, 8, 0),
          child: _screenHeader(context,
              title: 'HIVE', subtitle: 'NO BEE LINKED', renamable: false),
        ),
        Expanded(
          child: AnimatedBuilder(
            animation: Listenable.merge([_pulse, _bob]),
            builder: (context, _) => _idleQueen(context),
          ),
        ),
        SizedBox(
          height: MediaQuery.of(context).size.height * 0.42,
          child: _BeePickerPanel(),
        ),
      ],
    );
  }

  // The Queen waiting for an audience — dim slate halo, no petting (no linked BEE to bond with).
  Widget _idleQueen(BuildContext context) {
    final p = BeeTheme.of(context).palette;
    final pulse = _pulse.value;
    final bob = _bob.value;
    // scaleDown so the hero never overflows the (variable) space above the picker
    return Center(
      child: FittedBox(
        fit: BoxFit.scaleDown,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
        SizedBox(
          width: 220,
          height: 236,
          child: Stack(
            clipBehavior: Clip.none,
            alignment: Alignment.bottomCenter,
            children: [
              Positioned(
                bottom: 14,
                child: Opacity(
                  opacity: 0.45 + 0.30 * pulse,
                  child: Transform.scale(
                    scale: 0.92 + 0.14 * pulse,
                    child: Container(
                      width: 196,
                      height: 196,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        gradient: RadialGradient(colors: [
                          p.slate.withValues(alpha: 0.24),
                          Colors.transparent,
                        ], stops: const [0.0, 0.68]),
                      ),
                    ),
                  ),
                ),
              ),
              Transform.translate(
                offset: Offset(0, -6 * bob),
                child: Image.asset(queenPoseAsset(QueenPose.sleepy),
                    height: 224,
                    gaplessPlayback: true,
                    filterQuality: FilterQuality.medium,
                    fit: BoxFit.contain),
              ),
            ],
          ),
        ),
            const SizedBox(height: 12),
            Text('Pick a BEE to connect to the swarm',
                style: TextStyle(fontSize: 12, color: p.muted)),
          ],
        ),
      ),
    );
  }

  // A BEE in the hive: the hachi.png pixel-bee icon sitting in a soft mood-tinted
  // aura. The bee art is fixed amber/black; mood is carried honestly by the glow
  // colour behind it (not by recolouring the sprite).
  Widget _beeNode({
    required double size,
    required Color mood,
    required double glow,
    VoidCallback? onTap,
  }) {
    return GestureDetector(
      onTap: onTap,
      child: Container(
        width: size,
        height: size,
        decoration: BoxDecoration(
          shape: BoxShape.circle,
          gradient: RadialGradient(colors: [
            mood.withValues(alpha: 0.42),
            Colors.transparent,
          ], stops: const [0.2, 1.0]),
          boxShadow: [
            BoxShadow(color: mood.withValues(alpha: 0.65), blurRadius: glow),
          ],
        ),
        alignment: Alignment.center,
        child: Image.asset('assets/hachi.png',
            width: size * 0.86,
            height: size * 0.86,
            filterQuality: FilterQuality.none,
            fit: BoxFit.contain),
      ),
    );
  }
}

// ---- SWARM INTEL screen -----------------------------------------------------
class _SwarmScreen extends StatelessWidget {
  _SwarmScreen();
  @override
  Widget build(BuildContext context) {
    final networks =
        bee.observations.where((o) => o.kind == ObsKind.wifiAp).length;
    final threats =
        bee.observations.where((o) => o.kind == ObsKind.anomaly).length +
            bee.peers.fold<int>(
                0,
                (a, p) =>
                    a + p.obs.values.where((o) => o.kind == ObsKind.anomaly).length);
    final peers = bee.peers;

    // attributed observation feed: newest-heard peers first, a few obs each.
    final feed = <Widget>[];
    for (final p in peers) {
      final pm = _moodInfo(p.vpet?.mood);
      for (final o in p.obs.values.take(4)) {
        feed.add(_feedLine(p.label, o, pm.color));
      }
    }

    return ListView(
      padding: const EdgeInsets.fromLTRB(16, 12, 16, 16),
      children: [
        _screenHeader(context,
            title: 'SWARM INTEL', subtitle: 'MESH RELAY // ATTRIBUTED'),
        const SizedBox(height: 18),
        Row(
          children: [
            Expanded(child: _metricCard('NETWORKS SEEN', '$networks', _text)),
            const SizedBox(width: 10),
            Expanded(
              child: InkWell(
                borderRadius: BorderRadius.circular(10),
                onTap: () => Navigator.of(context).push(
                    MaterialPageRoute(builder: (_) => const _AlertsDashboard())),
                child: _metricCard('ACTIVE THREATS', '$threats',
                    threats > 0 ? _red : _text,
                    footer: bee.alerts.isEmpty ? 'no alerts' : 'TAP TO VIEW ›'),
              ),
            ),
          ],
        ),
        const SizedBox(height: 16),
        _StealthControl(),
        const SizedBox(height: 16),
        const Text('SWARM NODES',
            style: TextStyle(fontSize: 10.5, letterSpacing: 1, color: _muted)),
        const SizedBox(height: 8),
        if (peers.isEmpty)
          _emptyPanel('No peers heard yet. A second BEE in mesh range appears here.')
        else
          for (final p in peers) _peerRow(p),
        const SizedBox(height: 18),
        const Text('ATTRIBUTED OBSERVATIONS',
            style: TextStyle(fontSize: 10.5, letterSpacing: 1, color: _muted)),
        const SizedBox(height: 8),
        Container(
          decoration: BoxDecoration(
            color: _panelDark,
            border: Border.all(color: const Color(0xFF1C1F14)),
            borderRadius: BorderRadius.circular(10),
          ),
          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: feed.isEmpty
                ? [
                    const Text('no peer observations yet',
                        style: TextStyle(fontSize: 10, color: _muted))
                  ]
                : feed,
          ),
        ),
      ],
    );
  }

  Widget _metricCard(String label, String value, Color valueColor,
          {String? footer}) =>
      Container(
        decoration: BoxDecoration(
          color: _panel,
          border: Border.all(color: _border),
          borderRadius: BorderRadius.circular(10),
        ),
        padding: const EdgeInsets.all(12),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(label,
                style: const TextStyle(
                    fontSize: 9.5, letterSpacing: 1, color: _muted)),
            const SizedBox(height: 4),
            Text(value,
                style: TextStyle(
                    fontSize: 24, fontWeight: FontWeight.w800, color: valueColor)),
            if (footer != null) ...[
              const SizedBox(height: 3),
              Text(footer,
                  style: TextStyle(
                      fontSize: 8.5,
                      letterSpacing: 0.5,
                      color: footer.startsWith('TAP') ? _amber : _muted)),
            ],
          ],
        ),
      );

  Widget _peerRow(PeerState p) {
    final pm = _moodInfo(p.vpet?.mood);
    return Container(
      margin: const EdgeInsets.only(bottom: 8),
      decoration: BoxDecoration(
        color: _panel,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(10),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 13, vertical: 11),
      child: Row(
        children: [
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(p.label,
                    style: const TextStyle(
                        fontSize: 12.5,
                        fontWeight: FontWeight.w700,
                        color: _text)),
                const SizedBox(height: 2),
                Text('${p.recordCount} obs · heard ${p.ageSeconds}s ago',
                    style: const TextStyle(
                        fontSize: 9.5, letterSpacing: 0.5, color: _muted)),
              ],
            ),
          ),
          Text(p.vpet == null ? '—' : pm.label,
              style: TextStyle(
                  fontSize: 9.5,
                  fontWeight: FontWeight.w700,
                  letterSpacing: 0.5,
                  color: pm.color)),
        ],
      ),
    );
  }

  Widget _feedLine(String who, Observation o, Color color) {
    String what;
    switch (o.kind) {
      case ObsKind.wifiAp:
        what = 'AP ${(o.ssid?.isNotEmpty ?? false) ? '"${o.ssid}"' : o.macString}';
      case ObsKind.wifiSta:
        what = 'STA ${o.macString}';
      case ObsKind.bleDev:
        what = 'BLE ${o.macString}';
      case ObsKind.port:
        what = 'PORT ${o.macString}:${o.port}';
      case ObsKind.csiEvent:
        what = 'CSI motion';
      case ObsKind.anomaly:
        what = '⚠ ${o.anomLabel}${o.channel != 0 ? ' ch${o.channel}' : ''}';
      case ObsKind.shadow:
        what = '🎯 ${o.shadowHeadline}';
    }
    return Padding(
      padding: const EdgeInsets.only(bottom: 6),
      child: RichText(
        text: TextSpan(
          style: const TextStyle(fontSize: 10, height: 1.4, color: Color(0xFF8EA883)),
          children: [
            TextSpan(
                text: '$who ',
                style: TextStyle(color: color, fontWeight: FontWeight.w700)),
            TextSpan(text: what),
          ],
        ),
      ),
    );
  }

  Widget _emptyPanel(String msg) => Container(
        decoration: BoxDecoration(
          color: _panel,
          border: Border.all(color: _border),
          borderRadius: BorderRadius.circular(10),
        ),
        padding: const EdgeInsets.all(14),
        child: Text(msg, style: const TextStyle(fontSize: 10.5, color: _muted)),
      );
}

// Ambient Find My presence line for the alerts dashboard. Presence-only and deliberately plain —
// Find My devices are detection-only (see BleService.findMyNearby), never a threat.
String findMyReadout(int n) => n == 0 ? 'Find My nearby: none' : 'Find My nearby: $n';

// ---- Alerts dashboard -------------------------------------------------------
// Full-screen threat log reached by tapping the SWARM "ACTIVE THREATS" card. Unlike the
// scan tables (deduped by MAC), this reads bee.alerts — the append-only history — so a
// sustained flood shows as the stream of detections it actually is, with the firmware's
// fingerprint (deauth/disassoc, channel, signal, distinct-source count) per hit.
class _AlertsDashboard extends StatefulWidget {
  const _AlertsDashboard();
  @override
  State<_AlertsDashboard> createState() => _AlertsDashboardState();
}

class _AlertsDashboardState extends State<_AlertsDashboard> {
  // Threat types the operator has expanded to see individual hits. Collapsed by default so a
  // busy environment reads as a short list of threat *categories*, not an endless scroll of
  // every repeat — a chatty flooder can spam one category nonstop.
  final Set<AnomSubtype?> _expanded = {};

  // Severity tint: rogue APs (Pineapple/KARMA) and band-wide carpet spoofs read hot; a lone
  // pwnagotchi or a single targeted source is cooler.
  Color _tint(Observation o) => o.anomIsHot ? _red : _orange;

  String _age(int s) => s < 60 ? '${s}s ago' : '${s ~/ 60}m ${s % 60}s ago';

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      backgroundColor: Colors.transparent,
      appBar: AppBar(
        backgroundColor: _panelDark,
        foregroundColor: _amber,
        title: const Text('⚠  THREAT ALERTS',
            style: TextStyle(
                fontSize: 14, fontWeight: FontWeight.w800, letterSpacing: 1)),
      ),
      body: ListenableBuilder(
        listenable: bee,
        builder: (context, _) {
          final alerts = bee.alerts;
          // CYT ROLLBACK (DEFCON): ambient Find My readout hidden behind kShadowEnabled.
          final Widget findMy =
              kShadowEnabled ? _findMyLine(bee.findMyNearby) : const SizedBox.shrink();
          if (alerts.isEmpty) {
            return ListView(
              padding: const EdgeInsets.fromLTRB(14, 12, 14, 20),
              children: [
                findMy,
                const Padding(
                  padding: EdgeInsets.all(32),
                  child: Text(
                    'No threats detected.\n\nDeauth floods and rogue gear land here automatically.',
                    textAlign: TextAlign.center,
                    style: TextStyle(fontSize: 11.5, height: 1.6, color: _muted),
                  ),
                ),
              ],
            );
          }
          // Collapse the append-only history into one bucket per threat type, each sorted
          // newest-first. The dashboard then shows a handful of category cards instead of the
          // raw stream; tap a card to expand its individual detections.
          final groups = <AnomSubtype?, List<AlertEntry>>{};
          for (final a in alerts) {
            (groups[a.obs.anomKind] ??= []).add(a);
          }
          final cats = groups.entries.toList();
          for (final e in cats) {
            e.value.sort((x, y) => x.ageSeconds.compareTo(y.ageSeconds));
          }
          // Hottest categories on top, then whichever fired most recently.
          cats.sort((a, b) {
            final ah = a.value.first.obs.anomIsHot, bh = b.value.first.obs.anomIsHot;
            if (ah != bh) return ah ? -1 : 1;
            return a.value.first.ageSeconds.compareTo(b.value.first.ageSeconds);
          });

          final channels = alerts.map((a) => a.obs.channel).toSet()
            ..removeWhere((c) => c == 0);
          // Rogue gear sniffed nearby (pwnagotchi/pineapple/karma) vs deauth-style floods.
          final devices = alerts.where((a) => !a.obs.anomIsFlood).length;
          return ListView(
            padding: const EdgeInsets.fromLTRB(14, 12, 14, 20),
            children: [
              findMy,
              Row(
                children: [
                  Expanded(child: _summary('DETECTIONS', '${alerts.length}', _red)),
                  const SizedBox(width: 10),
                  Expanded(
                      child: _summary('CHANNELS HIT',
                          channels.isEmpty ? '—' : channels.join(' '), _amber)),
                  const SizedBox(width: 10),
                  Expanded(child: _summary('GEAR NEARBY', '$devices', _orange)),
                ],
              ),
              const SizedBox(height: 16),
              for (final e in cats) _categoryCard(e.key, e.value),
            ],
          );
        },
      ),
    );
  }

  // One collapsed row per threat type: count, freshest hit, distinct devices (or channels for
  // floods), and peak signal — expanding in place to the individual detections. Keeps the
  // dashboard to a few rows even when one chatty device spams a category.
  Widget _categoryCard(AnomSubtype? kind, List<AlertEntry> entries) {
    final rep = entries.first.obs; // most recent hit — representative of the category
    final tint = _tint(rep);
    final open = _expanded.contains(kind);
    final count = entries.length;
    final distinct = entries.map((e) => e.obs.macString).toSet().length;
    // Peak = closest (least-negative) non-zero RSSI across the category.
    int? peak;
    for (final e in entries) {
      final r = e.obs.rssi;
      if (r != 0 && (peak == null || r > peak)) peak = r;
    }
    final chans = entries.map((e) => e.obs.channel).toSet()..removeWhere((c) => c == 0);
    final sub = <String>[
      'latest ${_age(entries.first.ageSeconds)}',
      if (rep.anomIsFlood)
        (chans.isEmpty ? 'flood' : 'ch ${chans.join(' ')}')
      else
        '$distinct device${distinct == 1 ? '' : 's'}',
      if (peak != null) 'peak $peak dBm',
    ].join('  ·  ');

    return Container(
      margin: const EdgeInsets.only(bottom: 10),
      decoration: BoxDecoration(
        color: _panel,
        border: Border(left: BorderSide(color: tint, width: 3)),
        borderRadius: BorderRadius.circular(8),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          InkWell(
            onTap: () => setState(
                () => open ? _expanded.remove(kind) : _expanded.add(kind)),
            child: Padding(
              padding: const EdgeInsets.fromLTRB(13, 11, 11, 11),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      const Text('⚠', style: TextStyle(fontSize: 13)),
                      const SizedBox(width: 6),
                      Flexible(
                        child: Text(rep.anomHeadline,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                                fontSize: 12.5,
                                fontWeight: FontWeight.w800,
                                letterSpacing: 0.5,
                                color: tint)),
                      ),
                      const SizedBox(width: 7),
                      _badge(rep.anomBadge, rep.anomIsHot),
                      const SizedBox(width: 7),
                      _countPill(count, tint),
                      const Spacer(),
                      Icon(open ? Icons.expand_less : Icons.expand_more,
                          size: 18, color: _muted),
                    ],
                  ),
                  const SizedBox(height: 6),
                  Text(sub,
                      style: const TextStyle(
                          fontSize: 9.5,
                          letterSpacing: 0.3,
                          color: _muted,
                          fontFeatures: [FontFeature.tabularFigures()])),
                ],
              ),
            ),
          ),
          if (open)
            Padding(
              padding: const EdgeInsets.fromLTRB(10, 0, 10, 6),
              child: Column(children: [for (final a in entries) _alertCard(a)]),
            ),
        ],
      ),
    );
  }

  Widget _countPill(int n, Color c) => Container(
        decoration: BoxDecoration(
          color: c.withValues(alpha: 0.16),
          borderRadius: BorderRadius.circular(4),
        ),
        padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 1),
        child: Text('×$n',
            style: TextStyle(
                fontSize: 10, fontWeight: FontWeight.w800, color: c)),
      );

  // Ambient, non-threat Find My line — muted, no severity tint, with an honesty note that the
  // count is approximate because Find My devices rotate their address.
  Widget _findMyLine(int n) => Padding(
        padding: const EdgeInsets.only(bottom: 12),
        child: Row(
          children: [
            const Icon(Icons.bluetooth_searching, size: 13, color: _muted),
            const SizedBox(width: 6),
            Expanded(
              child: Text(
                '${findMyReadout(n)}  ·  approximate (addresses rotate)',
                style: const TextStyle(fontSize: 10, letterSpacing: 0.3, color: _muted),
              ),
            ),
          ],
        ),
      );

  Widget _summary(String label, String value, Color c) => Container(
        decoration: BoxDecoration(
          color: _panel,
          border: Border.all(color: _border),
          borderRadius: BorderRadius.circular(10),
        ),
        padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 11),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(label,
                style: const TextStyle(
                    fontSize: 8.5, letterSpacing: 0.8, color: _muted)),
            const SizedBox(height: 5),
            Text(value,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: TextStyle(
                    fontSize: 18, fontWeight: FontWeight.w800, color: c)),
          ],
        ),
      );

  Widget _alertCard(AlertEntry a) {
    final o = a.obs;
    final tint = _tint(o);
    // Detail rows + footer differ: floods carry intensity/spoofed-source; the device sniffers
    // carry a real source MAC instead (and multi-SSID carries its distinct-SSID count).
    final rows = <Widget>[
      if (o.channel != 0) _kv('CH', '${o.channel}'), // BLE hits carry no channel
      _kv('SIGNAL', '${o.rssi} dBm'),
    ];
    if (o.anomIsFlood) {
      rows.add(_kv('INTENSITY', '${o.anomIntensity}/win'));
      rows.add(_kv('SOURCES', o.anomSources == null ? '—' : '${o.anomSources}'));
    } else if (o.anomKind == AnomSubtype.multiSsid) {
      rows.add(_kv('SSIDS', '${o.anomIntensity}'));
    }
    rows.add(_kv('SEEN BY', a.sourceLabel));

    final String footer;
    switch (o.anomKind) {
      case AnomSubtype.pwnagotchi:
        footer = 'device  ${o.macString}';
        break;
      case AnomSubtype.pineapple:
        footer = 'src OUI  ${o.macString}  · spoofable';
        break;
      case AnomSubtype.multiSsid:
        footer = 'BSSID  ${o.macString}';
        break;
      case AnomSubtype.bleAirtag:
      case AnomSubtype.bleFlipper:
      case AnomSubtype.bleSkimmer:
      case AnomSubtype.bleFlock:
        footer = 'device  ${o.macString}';
        break;
      default:
        footer = 'spoofed src  ${o.macString}';
    }
    return Container(
      margin: const EdgeInsets.only(bottom: 10),
      decoration: BoxDecoration(
        color: _panel,
        border: Border(left: BorderSide(color: tint, width: 3)),
        borderRadius: BorderRadius.circular(8),
      ),
      padding: const EdgeInsets.fromLTRB(13, 11, 13, 11),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              const Text('⚠', style: TextStyle(fontSize: 13)),
              const SizedBox(width: 6),
              Flexible(
                child: Text(o.anomHeadline,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                        fontSize: 12.5,
                        fontWeight: FontWeight.w800,
                        letterSpacing: 0.5,
                        color: tint)),
              ),
              const SizedBox(width: 7),
              _badge(o.anomBadge, o.anomIsHot),
              const Spacer(),
              Text(_age(a.ageSeconds),
                  style: const TextStyle(fontSize: 9, color: _muted)),
            ],
          ),
          const SizedBox(height: 7),
          Wrap(spacing: 14, runSpacing: 4, children: rows),
          const SizedBox(height: 6),
          Text(footer,
              style: const TextStyle(
                  fontSize: 9.5,
                  letterSpacing: 0.5,
                  color: _muted,
                  fontFeatures: [FontFeature.tabularFigures()])),
        ],
      ),
    );
  }

  Widget _badge(String text, bool hot) {
    final c = hot ? _red : _orange;
    return Container(
      decoration: BoxDecoration(
        border: Border.all(color: c.withValues(alpha: 0.6)),
        borderRadius: BorderRadius.circular(4),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 5, vertical: 1),
      child: Text(text.toUpperCase(),
          style: TextStyle(
              fontSize: 8, letterSpacing: 0.8, fontWeight: FontWeight.w700, color: c)),
    );
  }

  Widget _kv(String k, String v) => Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        mainAxisSize: MainAxisSize.min,
        children: [
          Text(k,
              style: const TextStyle(
                  fontSize: 8, letterSpacing: 0.8, color: _muted)),
          const SizedBox(height: 1),
          Text(v,
              style: const TextStyle(
                  fontSize: 11, fontWeight: FontWeight.w600, color: _text)),
        ],
      );
}

// Beacon Cadence: named beacon-cadence presets. Writes CFG_BEACON_MS (benign, non-gated).
// The BEE exposes no cadence readback, so until the operator sets one this reflects the firmware
// default (Normal, 15 s) — highlighted but NOT written to the BEE on connect (it's already the
// default; see bee.beaconPreset staying null until a real set).
class _StealthControl extends StatelessWidget {
  _StealthControl();
  @override
  Widget build(BuildContext context) {
    // Display/highlight fall back to Normal when we haven't set (or read) a cadence yet — never
    // a phantom "default". This is UI-only: no write happens until the operator taps a chip.
    final effective = bee.beaconPreset ?? StealthPreset.normal;
    return Container(
      decoration: BoxDecoration(
        color: _panel,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(10),
      ),
      padding: const EdgeInsets.fromLTRB(14, 12, 14, 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              const Text('BEACON CADENCE',
                  style:
                      TextStyle(fontSize: 9.5, letterSpacing: 1, color: _muted)),
              const Spacer(),
              Text('BEACON: ${effective.label.toUpperCase()}',
                  style: TextStyle(
                      fontSize: 9.5,
                      fontWeight: FontWeight.w700,
                      color: effective == StealthPreset.dark ? _red : _green)),
            ],
          ),
          const SizedBox(height: 8),
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: [
              for (final p in StealthPreset.values)
                _presetChip(context, p, p == effective),
            ],
          ),
          const SizedBox(height: 8),
          Text(effective.blurb,
              style: const TextStyle(fontSize: 9.5, color: _muted, height: 1.4)),
        ],
      ),
    );
  }

  Widget _presetChip(BuildContext context, StealthPreset p, bool active) {
    final isDark = p == StealthPreset.dark;
    final accent = isDark ? _red : _amber;
    return GestureDetector(
      onTap: () async {
        final ok = await bee.setBeaconPreset(p);
        if (context.mounted) {
          ScaffoldMessenger.of(context).showSnackBar(SnackBar(
              content: Text(ok
                  ? 'Beacon set: ${p.label}${isDark ? ' (mesh-silent)' : ''}'
                  : 'Failed to set beacon cadence')));
        }
      },
      child: Container(
        decoration: BoxDecoration(
          color: active ? accent.withValues(alpha: 0.15) : Colors.transparent,
          border: Border.all(color: active ? accent : _border),
          borderRadius: BorderRadius.circular(20),
        ),
        padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 7),
        child: Text(p.label.toUpperCase(),
            style: TextStyle(
                fontSize: 11,
                fontWeight: FontWeight.w700,
                letterSpacing: 0.5,
                color: active ? accent : _muted)),
      ),
    );
  }
}

// ---- NETWORK screen (re-homed dashboard: telemetry/control/netscan + obs tabs) ----
class _NetworkScreen extends StatelessWidget {
  _NetworkScreen();
  @override
  Widget build(BuildContext context) {
    // WiFi tab = APs/STAs (+ CSI). Port results go to their own Hosts tab (grouped by host);
    // anomalies live in the Alerts dashboard, so keep both out of the flat WiFi list.
    final wifi = _sorted(bee.observations
        .where((o) =>
            o.kind != ObsKind.bleDev &&
            o.kind != ObsKind.port &&
            o.kind != ObsKind.anomaly)
        .toList());
    final ble =
        _sorted(bee.observations.where((o) => o.kind == ObsKind.bleDev).toList());
    final ports =
        bee.observations.where((o) => o.kind == ObsKind.port).toList();
    final hostCount = ports.map((o) => o.macString).toSet().length;
    return Column(
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(16, 12, 8, 0),
          child: _screenHeader(context,
              title: 'RECON', subtitle: 'THIS BEE // SCANS + SENSORS'),
        ),
        const SizedBox(height: 8),
        Padding(
          padding: const EdgeInsets.fromLTRB(12, 0, 12, 0),
          child: Column(
            children: [
              _ControlCard(),
              if (bee.netscanStatus != null) ...[
                const SizedBox(height: 8),
                _NetscanStatusCard(),
              ],
              const SizedBox(height: 8),
              _SensorsCard(),
            ],
          ),
        ),
        Expanded(
          child: DefaultTabController(
            length: 3,
            child: Column(
              children: [
                TabBar(
                  indicatorColor: _amber,
                  labelColor: _amber,
                  isScrollable: true,
                  tabAlignment: TabAlignment.center,
                  tabs: [
                    // Counts stay "total live items" (pinned + active + seen among what's
                    // currently in bee.observations) — matches the pre-sections behavior of
                    // wifi.length/ble.length. A pin whose device has aged out of the live
                    // table (shown only in the Pinned section from the pin store) isn't
                    // counted here, same as before sections existed.
                    Tab(text: '📶 WiFi (${wifi.length})'),
                    Tab(text: '🅱️ BLE (${ble.length})'),
                    Tab(text: '🔌 Hosts ($hostCount)'),
                  ],
                ),
                Expanded(
                  child: TabBarView(
                    children: [
                      SectionedObsList(
                        items: wifi,
                        pinKind: ObsKind.wifiAp,
                        empty: 'No WiFi findings yet.',
                        clearTitle: 'Clear seen WiFi networks?',
                        clearBody: 'Pinned networks are kept.',
                        onClear: bee.clearWifiHistory,
                      ),
                      SectionedObsList(
                        items: ble,
                        pinKind: ObsKind.bleDev,
                        empty: 'No BLE devices yet.',
                        clearTitle: 'Clear seen BLE devices?',
                        clearBody: 'Pinned devices are kept.',
                        onClear: bee.clearBleHistory,
                      ),
                      _HostResults(ports),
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

// RECON WiFi/BLE tab body: buckets one tab's items into 📌 Pinned / ● Active / ○ Seen
// sections. Public (not `_`-prefixed) so widget_test.dart can pump it directly for the
// section-routing test — same seam as QueenApp/findMyReadout elsewhere in this file.
//
// [pinKind] selects which pin-store bucket backs the Pinned section (ObsKind.wifiAp for the
// WiFi tab, ObsKind.bleDev for BLE) — per the resolved model, WiFi STAs are never shown as
// pinned even if somehow pinned, only APs.
class SectionedObsList extends StatefulWidget {
  final List<Observation> items;
  final ObsKind pinKind;
  final String empty;
  final String clearTitle;
  final String clearBody;
  final Future<void> Function() onClear;
  const SectionedObsList({
    super.key,
    required this.items,
    required this.pinKind,
    required this.empty,
    required this.clearTitle,
    required this.clearBody,
    required this.onClear,
  });

  static String _key(Observation o) => '${o.kind.name}:${o.macString}';

  // Reconstruct a display-only Observation from a pin-store snapshot for a pinned entry
  // whose device isn't currently in the live scan table (aged out / not seen this session).
  static Observation _fromPinned(PinnedObs p) {
    final sep = p.key.indexOf(':');
    final kindName = p.key.substring(0, sep);
    final macStr = p.key.substring(sep + 1);
    final kind = ObsKind.values.firstWhere((k) => k.name == kindName,
        orElse: () => ObsKind.values[p.kindIndex]);
    final mac = Uint8List.fromList(
        macStr.split(':').map((h) => int.parse(h, radix: 16)).toList());
    return Observation(
      kind: kind,
      mac: mac,
      rssi: p.rssi,
      active: false,
      ssid: kind == ObsKind.wifiAp ? p.label : null,
      name: kind == ObsKind.bleDev ? p.label : null,
    );
  }

  @override
  State<SectionedObsList> createState() => _SectionedObsListState();
}

class _SectionedObsListState extends State<SectionedObsList> {
  bool _seenCollapsed = false;

  @override
  Widget build(BuildContext context) {
    final items = widget.items;
    final pins = bee.pinnedFor(widget.pinKind);
    final pinnedKeys = pins.map((p) => p.key).toSet();
    final byKey = {for (final o in items) SectionedObsList._key(o): o};

    final active =
        items.where((o) => o.active && !pinnedKeys.contains(SectionedObsList._key(o))).toList()
          ..sort((a, b) => b.rssi.compareTo(a.rssi));
    final seenEpoch = DateTime.fromMillisecondsSinceEpoch(0);
    final seen =
        items.where((o) => !o.active && !pinnedKeys.contains(SectionedObsList._key(o))).toList()
          ..sort((a, b) => (bee.seenAt(SectionedObsList._key(b)) ?? seenEpoch)
              .compareTo(bee.seenAt(SectionedObsList._key(a)) ?? seenEpoch));

    final body = (pins.isEmpty && active.isEmpty && seen.isEmpty)
        ? Center(child: Text(widget.empty, style: const TextStyle(color: Colors.white38)))
        : ListView(
            padding: const EdgeInsets.symmetric(vertical: 4),
            children: [
              if (pins.isNotEmpty) ...[
                _sectionHeader('📌 PINNED'),
                for (final p in pins)
                  _ObsTile(
                    byKey[p.key] ?? SectionedObsList._fromPinned(p),
                    pinned: true,
                    active: byKey[p.key]?.active ?? false,
                    lastSeen: byKey.containsKey(p.key)
                        ? bee.seenAt(p.key)
                        : DateTime.fromMillisecondsSinceEpoch(p.lastSeenAtMs),
                  ),
              ],
              if (active.isNotEmpty) ...[
                _sectionHeader('● ACTIVE'),
                for (final o in active)
                  _ObsTile(o,
                      pinned: false, active: true, lastSeen: bee.seenAt(SectionedObsList._key(o))),
              ],
              if (seen.isNotEmpty) ...[
                _collapsibleHeader('○ SEEN', seen.length, _seenCollapsed,
                    () => setState(() => _seenCollapsed = !_seenCollapsed)),
                if (!_seenCollapsed)
                  for (final o in seen)
                    _ObsTile(o,
                        pinned: false,
                        active: false,
                        lastSeen: bee.seenAt(SectionedObsList._key(o))),
              ],
            ],
          );

    return Column(
      children: [
        Align(
          alignment: Alignment.centerRight,
          child: IconButton(
            icon: const Icon(Icons.delete_sweep, size: 20, color: _muted),
            tooltip: widget.clearTitle,
            onPressed: () =>
                _confirmClearObs(context, widget.clearTitle, widget.clearBody, widget.onClear),
          ),
        ),
        Expanded(child: body),
      ],
    );
  }
}

Widget _sectionHeader(String label) => Padding(
      padding: const EdgeInsets.fromLTRB(14, 10, 14, 4),
      child: Text(label,
          style: const TextStyle(
              fontSize: 11, fontWeight: FontWeight.w700, letterSpacing: 0.6, color: _muted)),
    );

// A section header the user can tap to collapse/expand its list (used for the long "Seen"
// list). The label Text is kept standalone so tests/lookups still match on it exactly; the
// chevron + count ride alongside it.
Widget _collapsibleHeader(String label, int count, bool collapsed, VoidCallback onTap) =>
    InkWell(
      onTap: onTap,
      child: Padding(
        padding: const EdgeInsets.fromLTRB(11, 10, 14, 4),
        child: Row(
          children: [
            Icon(collapsed ? Icons.chevron_right : Icons.expand_more, size: 18, color: _muted),
            const SizedBox(width: 3),
            Text(label,
                style: const TextStyle(
                    fontSize: 11, fontWeight: FontWeight.w700, letterSpacing: 0.6, color: _muted)),
            const SizedBox(width: 6),
            Text('$count', style: const TextStyle(fontSize: 11, color: _dim)),
          ],
        ),
      ),
    );

Future<void> _confirmClearObs(
    BuildContext context, String title, String body, Future<void> Function() onClear) async {
  final ok = await showDialog<bool>(
    context: context,
    builder: (ctx) => AlertDialog(
      backgroundColor: _panel,
      title: Text(title, style: const TextStyle(color: _text, fontSize: 16)),
      content: Text(body, style: const TextStyle(color: _muted, fontSize: 13)),
      actions: [
        TextButton(onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
        FilledButton(
          style: FilledButton.styleFrom(backgroundColor: _red, foregroundColor: _ink),
          onPressed: () => Navigator.pop(ctx, true),
          child: const Text('CLEAR'),
        ),
      ],
    ),
  );
  if (ok == true) await onClear();
}

/// Relative "last seen" label for the Seen section ("just now" / "3m ago" / "2h ago" / "1d ago").
String _ago(DateTime t) {
  final d = DateTime.now().difference(t);
  if (d.inSeconds < 60) return 'just now';
  if (d.inMinutes < 60) return '${d.inMinutes}m ago';
  if (d.inHours < 24) return '${d.inHours}h ago';
  return '${d.inDays}d ago';
}

// ---- Scan results: OBS_PORT records grouped by host --------------------------
// netscan streams one OBS_PORT per open port (host IPv4 packed into mac[0..3], port, proto).
// The status card only ever showed a count; this view groups them into per-host service lists.
const Map<int, String> _wellKnownPorts = {
  21: 'ftp', 22: 'ssh', 23: 'telnet', 25: 'smtp', 53: 'dns', 67: 'dhcp',
  80: 'http', 110: 'pop3', 123: 'ntp', 135: 'msrpc', 139: 'netbios',
  143: 'imap', 161: 'snmp', 389: 'ldap', 443: 'https', 445: 'smb',
  554: 'rtsp', 587: 'smtp', 631: 'ipp', 993: 'imaps', 995: 'pop3s',
  1433: 'mssql', 1723: 'pptp', 1883: 'mqtt', 3306: 'mysql', 3389: 'rdp',
  5060: 'sip', 5432: 'postgres', 5900: 'vnc', 6379: 'redis', 8080: 'http-alt',
  8443: 'https-alt', 8883: 'mqtts', 9100: 'jetdirect', 27017: 'mongodb',
};

String _serviceName(int port) => _wellKnownPorts[port] ?? '—';

class _HostResults extends StatelessWidget {
  final List<Observation> ports;
  const _HostResults(this.ports);

  // host IPv4 lives in the first 4 bytes of the OBS_PORT mac field (last 2 are zero padding).
  static String _hostIp(Observation o) =>
      '${o.mac[0]}.${o.mac[1]}.${o.mac[2]}.${o.mac[3]}';

  @override
  Widget build(BuildContext context) {
    if (ports.isEmpty) {
      return const Center(
        child: Padding(
          padding: EdgeInsets.all(28),
          child: Text(
            'No scan results yet.\n\nPick a WiFi network and run a scan.',
            textAlign: TextAlign.center,
            style: TextStyle(fontSize: 11.5, height: 1.6, color: Colors.white38),
          ),
        ),
      );
    }
    // group by host, sort hosts by IP (numeric), ports ascending within a host.
    final byHost = <String, List<Observation>>{};
    for (final o in ports) {
      byHost.putIfAbsent(_hostIp(o), () => []).add(o);
    }
    int ipKey(String ip) {
      final p = ip.split('.').map(int.parse).toList();
      return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    }
    final hosts = byHost.keys.toList()..sort((a, b) => ipKey(a).compareTo(ipKey(b)));

    return ListView(
      padding: const EdgeInsets.fromLTRB(12, 8, 12, 16),
      children: [
        for (final host in hosts) _hostCard(host, byHost[host]!),
      ],
    );
  }

  Widget _hostCard(String host, List<Observation> hostPorts) {
    hostPorts.sort((a, b) => (a.port ?? 0).compareTo(b.port ?? 0));
    // port 0 is a "host alive" marker from a ping sweep, not a real open port.
    final openCount = hostPorts.where((o) => (o.port ?? 0) != 0).length;
    return Container(
      margin: const EdgeInsets.only(bottom: 10),
      decoration: BoxDecoration(
        color: _panel,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(10),
      ),
      padding: const EdgeInsets.fromLTRB(13, 11, 13, 11),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              const Icon(Icons.dns, size: 15, color: _amber),
              const SizedBox(width: 7),
              Text(host,
                  style: const TextStyle(
                      fontSize: 13,
                      fontWeight: FontWeight.w700,
                      letterSpacing: 0.5,
                      color: _text)),
              const Spacer(),
              Text(openCount > 0 ? '$openCount open' : 'alive',
                  style: const TextStyle(fontSize: 9.5, color: _muted)),
            ],
          ),
          const SizedBox(height: 9),
          Wrap(
            spacing: 7,
            runSpacing: 7,
            children: [for (final o in hostPorts) _portChip(o)],
          ),
        ],
      ),
    );
  }

  Widget _portChip(Observation o) {
    // port 0 = a ping-sweep "host alive" marker (no specific open port).
    if ((o.port ?? 0) == 0) {
      return Container(
        decoration: BoxDecoration(
          color: _panelDark,
          border: Border.all(color: _green.withValues(alpha: 0.5)),
          borderRadius: BorderRadius.circular(6),
        ),
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 5),
        child: const Text('● ALIVE',
            style: TextStyle(
                fontSize: 10, fontWeight: FontWeight.w700, letterSpacing: 0.5, color: _green)),
      );
    }
    final proto = o.proto == 17 ? 'udp' : 'tcp';
    final svc = _serviceName(o.port ?? 0);
    return Container(
      decoration: BoxDecoration(
        color: _panelDark,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(6),
      ),
      padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 5),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Text('${o.port}',
              style: const TextStyle(
                  fontSize: 12, fontWeight: FontWeight.w700, color: _amber)),
          Text('/$proto',
              style: const TextStyle(fontSize: 9.5, color: _muted)),
          if (svc != '—') ...[
            const SizedBox(width: 6),
            Text(svc,
                style: const TextStyle(fontSize: 10, color: _text)),
          ],
        ],
      ),
    );
  }
}

class _NetscanStatusCard extends StatelessWidget {
  _NetscanStatusCard();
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
        tint = _amber;
      case NetscanState.scanning:
        leading = const SizedBox(
            width: 22, height: 22, child: CircularProgressIndicator(strokeWidth: 2));
        title = 'Scanning "${s.ssid}"…';
        subtitle = '${s.hasIp ? '${s.ip}  ·  ' : ''}$counts so far';
        tint = _amber;
      case NetscanState.done:
        final aborted = s.reason == NetscanReason.aborted;
        leading = Icon(aborted ? Icons.stop_circle : Icons.check_circle,
            color: aborted ? Colors.orangeAccent : Colors.greenAccent);
        title = 'Scanned "${s.ssid}"${aborted ? ' (stopped early)' : ''}';
        subtitle = s.ports == 0
            ? 'no open ports found · ${s.hosts} host(s)'
            : '$counts · see 🔌 Hosts tab';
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

// Thin RECON status line: the live scan/radio channel + a hint pointing at the AP-tap
// netscan flow (tapping an AP in the WiFi list joins + port-scans it — see _ObsTile /
// _netscanPicker). A netscan in progress surfaces its own _NetscanStatusCard with a Stop.
// NOT const (reads the mutable global `bee`; see the file-header note).
class _ControlCard extends StatelessWidget {
  _ControlCard();
  @override
  Widget build(BuildContext context) {
    final ch = bee.radioStatus?.channel;
    return Card(
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
        child: Row(
          children: [
            const Icon(Icons.wifi_tethering, size: 16, color: _amber),
            const SizedBox(width: 8),
            Text('radio ch ${ch?.toString() ?? '—'}',
                style: const TextStyle(
                    color: _text, fontSize: 12, fontWeight: FontWeight.w600)),
            const SizedBox(width: 12),
            Expanded(
              child: Text(
                'Tap an AP in the list to join + port-scan it.',
                style: Theme.of(context).textTheme.bodySmall?.copyWith(color: _dim),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

// Recon sensors block (lives on RECON, under the scan status line): PCAP capture arm/disarm,
// CSI motion tripwire arm/disarm, and the pcap channel picker. Same toggles/commands as before —
// only the home tab moved (was in Settings). NOT const (reads the mutable global `bee`).
class _SensorsCard extends StatelessWidget {
  _SensorsCard();
  @override
  Widget build(BuildContext context) {
    final capturing = bee.pcapOn;
    final motionArmed = bee.csiOn;
    return Container(
      decoration: BoxDecoration(
        color: _panel,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(10),
      ),
      padding: const EdgeInsets.all(14),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Wrap(
            spacing: 8,
            runSpacing: 8,
            crossAxisAlignment: WrapCrossAlignment.center,
            children: [
              _sensorToggle(
                running: capturing,
                idleLabel: 'Capture',
                runningLabel: 'Stop capture',
                idleIcon: Icons.fiber_manual_record,
                onTap: () => bee.setPcapCapture(!capturing),
              ),
              _sensorToggle(
                running: motionArmed,
                idleLabel: 'Motion',
                runningLabel: 'Disarm',
                idleIcon: Icons.sensors,
                onTap: () => bee.setCsiCapture(!motionArmed),
              ),
              _channelPicker(),
            ],
          ),
          const SizedBox(height: 8),
          if (motionArmed) _MotionBanner(),
          const Text(
              'PCAP writes a .pcap to the BEE’s microSD (/pcaps), openable in Wireshark. '
              'Motion arms the CSI tripwire — passive WiFi motion sensing off nearby beacons.',
              style: TextStyle(color: _dim, fontSize: 10.5, height: 1.3)),
        ],
      ),
    );
  }

  // Channel to tap. 0 = follow the radio's home channel; 1-13 pin a specific channel.
  Widget _channelPicker() => DropdownButton<int>(
        value: bee.pcapChannel,
        onChanged: (v) => v == null ? null : bee.setPcapChannel(v),
        items: [
          const DropdownMenuItem(value: 0, child: Text('Ch: home')),
          for (var c = 1; c <= 13; c++)
            DropdownMenuItem(value: c, child: Text('Ch $c')),
        ],
      );

  Widget _sensorToggle({
    required bool running,
    required String idleLabel,
    required String runningLabel,
    required IconData idleIcon,
    required VoidCallback onTap,
  }) =>
      FilledButton.icon(
        style: running
            ? FilledButton.styleFrom(backgroundColor: _red, foregroundColor: _ink)
            : null,
        onPressed: onTap,
        icon: Icon(running ? Icons.stop : idleIcon, size: 18),
        label: Text(running ? runningLabel : idleLabel),
      );
}

// CSI tripwire status line, shown under the controls while Motion is armed. Calm ("armed —
// no motion") when quiet; flares red ("MOTION DETECTED") with the source AP + doppler intensity
// for a few seconds after each CSI event. NOT const (reads the mutable global `bee`).
class _MotionBanner extends StatelessWidget {
  @override
  Widget build(BuildContext context) {
    final active = bee.motionActive;
    final last = bee.lastMotion;
    final count = bee.motionCount;
    final fg = active ? _red : _muted;
    final detail = last == null ? '' : ' · ${last.macString} · dq=${last.dopplerCq}';
    final tally = count == 0
        ? ''
        : ' · $count event${count == 1 ? '' : 's'} this session';
    return Container(
      margin: const EdgeInsets.only(bottom: 8),
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
      decoration: BoxDecoration(
        color: active ? _red.withValues(alpha: 0.16) : Colors.white10,
        borderRadius: BorderRadius.circular(8),
        border: Border.all(color: active ? _red : Colors.white24),
      ),
      child: Row(
        children: [
          Icon(active ? Icons.directions_run : Icons.shield_moon, size: 18, color: fg),
          const SizedBox(width: 8),
          Expanded(
            child: Text(
              active ? 'MOTION DETECTED$detail' : 'Tripwire armed — no motion$tally',
              style: TextStyle(
                fontSize: 11.5,
                color: fg,
                fontWeight: active ? FontWeight.bold : FontWeight.normal,
              ),
            ),
          ),
        ],
      ),
    );
  }
}

class _ObsTile extends StatelessWidget {
  final Observation o;
  final bool pinned;
  final bool active;
  final DateTime? lastSeen;
  const _ObsTile(this.o, {this.pinned = false, this.active = true, this.lastSeen});
  @override
  Widget build(BuildContext context) {
    final named =
        o.kind == ObsKind.bleDev ? (o.name?.isNotEmpty ?? false) : (o.ssid?.isNotEmpty ?? false);
    final tappable = o.kind == ObsKind.wifiAp;
    final title = named
        ? (o.kind == ObsKind.bleDev ? o.name! : o.ssid!)
        : (o.kind == ObsKind.wifiAp ? '‹hidden network›' : o.macString);
    final key = '${o.kind.name}:${o.macString}';
    final subtitle = (!active && lastSeen != null)
        ? '${o.toString()} · last seen ${_ago(lastSeen!)}'
        : o.toString();
    return ListTile(
      dense: true,
      leading: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(Icons.circle, size: 8, color: active ? _amber : Colors.white24),
          const SizedBox(width: 6),
          Text(_kindEmoji(o.kind)),
        ],
      ),
      title: Text(title),
      subtitle: Text(subtitle),
      trailing: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          if (o.rssi != 0) Text('${o.rssi}'),
          const SizedBox(width: 4),
          if (tappable) ...[
            const SizedBox(width: 2),
            const Icon(Icons.travel_explore, size: 18, color: _amber),
          ],
          IconButton(
            icon: Icon(pinned ? Icons.push_pin : Icons.push_pin_outlined,
                size: 18, color: pinned ? _amber : Colors.white38),
            tooltip: pinned ? 'Unpin' : 'Pin',
            onPressed: () => pinned ? bee.unpin(key) : bee.pin(o),
          ),
        ],
      ),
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
      case ObsKind.shadow:
        return '🎯';
    }
  }
}

// ---- CHAT: directed-message pairing (MVP #8, M4) ----------------------------
// Pair two BEEs by QR: each BEE shows its Identity (node_id + X25519 pubkey) as a QR; scanning a
// peer's QR writes AddFriend to the *connected* BEE so it can derive the pairwise key. The M5 phase
// turns these friend rows into live conversations; here we establish + list the pairings.
// This BEE's pairing QR (+ copyable code). Shared by CHAT (pair a peer) and SETTINGS (device card).
Future<void> _showMyQrDialog(BuildContext context, BeeIdentity id) async {
  await showDialog<void>(
    context: context,
    builder: (ctx) => AlertDialog(
      backgroundColor: _panel,
      title: Text('BEE-${id.nodeId.toRadixString(16).padLeft(4, '0').toUpperCase()}',
          style: const TextStyle(color: _text, fontSize: 16)),
      content: SizedBox(
        width: 280,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            // Hard-bounded white box (QrImageView needs explicit pixel bounds, and the light
            // quiet-zone lets scanners read it against the dark theme).
            Container(
              width: 248,
              height: 248,
              alignment: Alignment.center,
              color: Colors.white,
              child: QrImageView(
                data: id.qrEncode(),
                version: QrVersions.auto,
                size: 224,
                gapless: true,
                backgroundColor: Colors.white,
                eyeStyle: const QrEyeStyle(eyeShape: QrEyeShape.square, color: Color(0xFF000000)),
                dataModuleStyle: const QrDataModuleStyle(
                    dataModuleShape: QrDataModuleShape.square, color: Color(0xFF000000)),
                errorStateBuilder: (ctx, err) => const Center(
                  child: Text('QR render failed', style: TextStyle(color: Colors.red, fontSize: 12)),
                ),
              ),
            ),
            const SizedBox(height: 12),
            const Text('Have another operator scan this to pair their BEE with this one.',
                textAlign: TextAlign.center,
                style: TextStyle(color: _muted, fontSize: 11, height: 1.4)),
            const SizedBox(height: 8),
            // Fallback if the camera scan is awkward: the pairing code as copyable text.
            SelectableText(
              id.qrEncode(),
              textAlign: TextAlign.center,
              style: const TextStyle(color: _dim, fontSize: 10, fontFamily: 'monospace'),
            ),
          ],
        ),
      ),
      actions: [
        TextButton(onPressed: () => Navigator.pop(ctx), child: const Text('Close')),
      ],
    ),
  );
}

class _ChatScreen extends StatelessWidget {
  _ChatScreen();

  @override
  Widget build(BuildContext context) {
    return Column(
      children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(16, 12, 8, 0),
          child: _screenHeader(context, title: 'CHAT', subtitle: 'DIRECTED // END-TO-END ENCRYPTED'),
        ),
        const SizedBox(height: 8),
        Expanded(
          child: bee.supportsMessaging
              ? ListView(
                  padding: const EdgeInsets.fromLTRB(12, 0, 12, 20),
                  children: [
                    _myCodeCard(context),
                    const SizedBox(height: 10),
                    _pairButton(context),
                    const SizedBox(height: 16),
                    _friendsHeader(),
                    const SizedBox(height: 6),
                    ..._friendRows(context),
                  ],
                )
              : _unsupportedNotice(),
        ),
      ],
    );
  }

  Widget _unsupportedNotice() => Center(
        child: Padding(
          padding: const EdgeInsets.all(28),
          child: Text(
            "This BEE's firmware has no messaging service.\nFlash a build with directed messaging to pair + chat.",
            textAlign: TextAlign.center,
            style: const TextStyle(color: _muted, fontSize: 12, height: 1.5),
          ),
        ),
      );

  // The connected BEE's own pairing code — hand it to another operator to scan so their BEE learns
  // this one. Reciprocal: this BEE only learns a peer once you scan the peer's QR (the Pair button).
  Widget _myCodeCard(BuildContext context) {
    final id = bee.myIdentity;
    return Container(
      decoration: BoxDecoration(
        color: _panel,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(10),
      ),
      padding: const EdgeInsets.fromLTRB(14, 12, 14, 12),
      child: Row(
        children: [
          const Icon(Icons.qr_code_2, color: _amber, size: 26),
          const SizedBox(width: 12),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                const Text('THIS BEE',
                    style: TextStyle(color: _dim, fontSize: 10, letterSpacing: 1.2)),
                const SizedBox(height: 3),
                Text(id == null ? 'identity unavailable' : 'BEE-${id.nodeId.toRadixString(16).padLeft(4, '0').toUpperCase()}',
                    style: const TextStyle(color: _text, fontSize: 14, fontWeight: FontWeight.w700)),
              ],
            ),
          ),
          TextButton.icon(
            onPressed: id == null ? null : () => _showMyQrDialog(context, id),
            icon: const Icon(Icons.visibility, size: 18),
            label: const Text('Show QR'),
            style: TextButton.styleFrom(foregroundColor: _amber),
          ),
        ],
      ),
    );
  }

  Widget _pairButton(BuildContext context) => SizedBox(
        width: double.infinity,
        child: FilledButton.icon(
          style: FilledButton.styleFrom(backgroundColor: _amber, foregroundColor: _ink),
          onPressed: () => _scanAndPair(context),
          icon: const Icon(Icons.qr_code_scanner),
          label: const Text('Pair a BEE (scan its QR)'),
        ),
      );

  Widget _friendsHeader() => Row(
        children: [
          const Text('PAIRED BEES',
              style: TextStyle(color: _dim, fontSize: 10, letterSpacing: 1.4)),
          const SizedBox(width: 8),
          Text('${bee.friends.length}',
              style: const TextStyle(color: _muted, fontSize: 10)),
        ],
      );

  List<Widget> _friendRows(BuildContext context) {
    final friends = bee.friends;
    if (friends.isEmpty) {
      return [
        Padding(
          padding: const EdgeInsets.symmetric(vertical: 18),
          child: Text('No paired BEEs yet. Scan a BEE’s QR to pair.',
              style: const TextStyle(color: _muted, fontSize: 12)),
        ),
      ];
    }
    return friends.map((f) {
      final thread = bee.thread(f.nodeId);
      final last = thread.isEmpty ? null : thread.last;
      final preview = last == null
          ? 'BEE-${f.code} · paired'
          : '${last.mine ? "→ " : ""}${last.text}';
      return Dismissible(
        key: ValueKey('friend-${f.nodeId}'),
        direction: DismissDirection.endToStart,
        background: _unpairBackground(),
        confirmDismiss: (_) => _confirmUnpair(context, f),
        child: Container(
        margin: const EdgeInsets.only(bottom: 8),
        decoration: BoxDecoration(
          color: _panelDark,
          border: Border.all(color: _border),
          borderRadius: BorderRadius.circular(8),
        ),
        child: ListTile(
          leading: const Icon(Icons.hexagon_outlined, color: _amber, size: 22),
          title: Text(f.label, style: const TextStyle(color: _text, fontSize: 13)),
          subtitle: Text(preview,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: const TextStyle(color: _muted, fontSize: 11)),
          trailing: const Icon(Icons.chevron_right, color: _dim, size: 18),
          onTap: () => Navigator.of(context).push(
            MaterialPageRoute(builder: (_) => _ConversationPage(nodeId: f.nodeId)),
          ),
        ),
        ),
      );
    }).toList();
  }

  // Red "swipe to unpair" backdrop revealed as a friend tile is dragged left.
  Widget _unpairBackground() => Container(
        margin: const EdgeInsets.only(bottom: 8),
        alignment: Alignment.centerRight,
        padding: const EdgeInsets.only(right: 20),
        decoration: BoxDecoration(
          color: _red.withValues(alpha: 0.18),
          border: Border.all(color: _red),
          borderRadius: BorderRadius.circular(8),
        ),
        child: const Row(
          mainAxisAlignment: MainAxisAlignment.end,
          children: [
            Icon(Icons.link_off, color: _red, size: 18),
            SizedBox(width: 6),
            Text('UNPAIR',
                style: TextStyle(color: _red, fontSize: 12, fontWeight: FontWeight.bold)),
          ],
        ),
      );

  // Confirm + perform an unpair. Returns true (let the Dismissible remove the tile) only after the
  // friend is actually forgotten; the RemoveFriend write is best-effort so we report whether the
  // connected BEE was told vs. removed phone-side only.
  Future<bool> _confirmUnpair(BuildContext context, Friend f) async {
    final messenger = ScaffoldMessenger.of(context);
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: _panel,
        title: Text('Unpair ${f.label}?', style: const TextStyle(color: _text, fontSize: 16)),
        content: const Text(
            'The BEE forgets this peer’s key and the conversation is removed from this phone. '
            'Re-pair anytime by scanning its QR.',
            style: TextStyle(color: _muted, fontSize: 13)),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
          FilledButton(
              style: FilledButton.styleFrom(backgroundColor: _red, foregroundColor: _ink),
              onPressed: () => Navigator.pop(ctx, true),
              child: const Text('UNPAIR')),
        ],
      ),
    );
    if (ok != true) return false;
    final toldBee = await bee.unpairFriend(f.nodeId);
    messenger.showSnackBar(SnackBar(
      content: Text(toldBee
          ? 'Unpaired ${f.label}'
          : 'Removed ${f.label} · BEE offline, it keeps the key until reconnected'),
    ));
    return true;
  }

  Future<void> _scanAndPair(BuildContext context) async {
    final messenger = ScaffoldMessenger.of(context);
    final peer = await Navigator.of(context).push<BeeIdentity>(
      MaterialPageRoute(builder: (_) => const _ScanPairPage()),
    );
    if (peer == null) return; // cancelled / nothing scanned
    if (!context.mounted) return;

    final nickCtl = TextEditingController();
    final confirm = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: _panel,
        title: Text('Pair BEE-${peer.nodeId.toRadixString(16).padLeft(4, '0').toUpperCase()}?',
            style: const TextStyle(color: _text, fontSize: 16)),
        content: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            const Text('This teaches the connected BEE this peer’s key so it can send/receive '
                'encrypted messages with it.',
                style: TextStyle(color: _muted, fontSize: 12, height: 1.4)),
            const SizedBox(height: 12),
            TextField(
              controller: nickCtl,
              style: const TextStyle(color: _text),
              decoration: const InputDecoration(labelText: 'Nickname (optional)', hintText: 'e.g. Hive Beta'),
            ),
          ],
        ),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
          FilledButton(
            style: FilledButton.styleFrom(backgroundColor: _amber, foregroundColor: _ink),
            onPressed: () => Navigator.pop(ctx, true),
            child: const Text('Pair'),
          ),
        ],
      ),
    );
    if (confirm != true) return;

    final ok = await bee.pairFriend(peer, nick: nickCtl.text);
    messenger.showSnackBar(SnackBar(
      content: Text(ok
          ? 'Paired BEE-${peer.nodeId.toRadixString(16).padLeft(4, '0').toUpperCase()}'
          : 'Pairing failed (messaging unsupported or write error).'),
    ));
  }
}

// Full-screen camera scanner that returns the first valid BEE pairing identity (or null on back).
class _ScanPairPage extends StatefulWidget {
  const _ScanPairPage();
  @override
  State<_ScanPairPage> createState() => _ScanPairPageState();
}

class _ScanPairPageState extends State<_ScanPairPage> {
  final _controller = MobileScannerController();
  bool _handled = false; // guard: onDetect fires repeatedly; act on the first valid code only

  @override
  void dispose() {
    _controller.dispose();
    super.dispose();
  }

  void _onDetect(BarcodeCapture capture) {
    if (_handled) return;
    for (final bc in capture.barcodes) {
      final id = BeeIdentity.qrDecode(bc.rawValue ?? '');
      if (id != null) {
        _handled = true;
        Navigator.of(context).pop(id);
        return;
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      backgroundColor: Colors.black,
      appBar: AppBar(
        title: const Text('Scan a BEE QR'),
        backgroundColor: Colors.transparent,
      ),
      body: Stack(
        children: [
          MobileScanner(controller: _controller, onDetect: _onDetect),
          const Align(
            alignment: Alignment.bottomCenter,
            child: Padding(
              padding: EdgeInsets.only(bottom: 40),
              child: Text('Point at the other BEE’s pairing QR',
                  style: TextStyle(color: Colors.white70, fontSize: 12)),
            ),
          ),
        ],
      ),
    );
  }
}

// ---- CHAT: a single conversation (MVP #8, M5) -------------------------------
// A pushed route, so it lives OUTSIDE HomeScreen's top-level ListenableBuilder — it wraps its own
// so inbound MsgStream messages (which land in bee._threads) repaint it live. Session-scoped: the
// thread empties on disconnect (no on-phone history store yet).
class _ConversationPage extends StatefulWidget {
  final int nodeId;
  const _ConversationPage({required this.nodeId});
  @override
  State<_ConversationPage> createState() => _ConversationPageState();
}

class _ConversationPageState extends State<_ConversationPage> {
  final _input = TextEditingController();
  final _scroll = ScrollController();
  bool _sending = false;

  @override
  void dispose() {
    _input.dispose();
    _scroll.dispose();
    super.dispose();
  }

  void _scrollToEnd() {
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (_scroll.hasClients) {
        _scroll.jumpTo(_scroll.position.maxScrollExtent);
      }
    });
  }

  Future<void> _send() async {
    final text = _input.text.trim();
    if (text.isEmpty || _sending) return;
    setState(() => _sending = true);
    final ok = await bee.sendMessage(widget.nodeId, text);
    if (!mounted) return;
    setState(() => _sending = false);
    if (ok) {
      _input.clear();
    } else {
      ScaffoldMessenger.of(context).showSnackBar(const SnackBar(
        content: Text('Not sent — message too long, BEE offline, or not paired.'),
      ));
    }
  }

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: bee,
      builder: (context, _) {
        final f = bee.friend(widget.nodeId);
        final title = f?.label ?? 'BEE-${widget.nodeId.toRadixString(16).padLeft(4, '0').toUpperCase()}';
        final msgs = bee.thread(widget.nodeId);
        _scrollToEnd();
        return Scaffold(
          backgroundColor: Colors.transparent,
          appBar: AppBar(
            backgroundColor: _panelDark,
            title: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(title, style: const TextStyle(color: _text, fontSize: 15)),
                Text('E2E encrypted · directed',
                    style: const TextStyle(color: _muted, fontSize: 10)),
              ],
            ),
          ),
          body: Column(
            children: [
              Expanded(
                child: msgs.isEmpty
                    ? Center(
                        child: Text('No messages yet. Say hi 🐝',
                            style: const TextStyle(color: _muted, fontSize: 12)),
                      )
                    : ListView.builder(
                        controller: _scroll,
                        padding: const EdgeInsets.fromLTRB(12, 12, 12, 8),
                        itemCount: msgs.length,
                        itemBuilder: (_, i) => _bubble(msgs[i]),
                      ),
              ),
              _composer(),
            ],
          ),
        );
      },
    );
  }

  Widget _bubble(ChatMessage m) {
    final failed = m.state == SendState.failed;
    return Align(
      alignment: m.mine ? Alignment.centerRight : Alignment.centerLeft,
      child: Column(
        crossAxisAlignment: m.mine ? CrossAxisAlignment.end : CrossAxisAlignment.start,
        children: [
          Container(
            margin: const EdgeInsets.only(top: 4),
            padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 8),
            constraints: BoxConstraints(maxWidth: MediaQuery.of(context).size.width * 0.75),
            decoration: BoxDecoration(
              color: m.mine ? _amber.withValues(alpha: 0.16) : _panel,
              border: Border.all(
                  color: failed
                      ? Colors.redAccent.withValues(alpha: 0.7)
                      : m.mine
                          ? _amber.withValues(alpha: 0.5)
                          : _border),
              borderRadius: BorderRadius.circular(10),
            ),
            child: Text(m.text, style: const TextStyle(color: _text, fontSize: 13, height: 1.3)),
          ),
          if (m.mine) _receipt(m),
        ],
      ),
    );
  }

  // Outbound delivery receipt (M6): a spinner while awaiting ACK, ✓ once the recipient BEE accepted
  // it (delivered to its phone or SD-queued), ✗ + tap-to-retry if it never got acknowledged.
  Widget _receipt(ChatMessage m) {
    switch (m.state) {
      case SendState.sending:
        return const Padding(
          padding: EdgeInsets.only(top: 2, right: 2),
          child: SizedBox(
              width: 9, height: 9, child: CircularProgressIndicator(strokeWidth: 1.4, color: _muted)),
        );
      case SendState.delivered:
        return const Padding(
          padding: EdgeInsets.only(top: 2, right: 2),
          child: Text('✓ delivered', style: TextStyle(color: _muted, fontSize: 9)),
        );
      case SendState.failed:
        return Padding(
          padding: const EdgeInsets.only(top: 2, right: 2),
          child: GestureDetector(
            onTap: () => _retry(m),
            child: const Text('✗ not delivered · tap to retry',
                style: TextStyle(color: Colors.redAccent, fontSize: 9)),
          ),
        );
      case null:
        return const SizedBox.shrink();
    }
  }

  Future<void> _retry(ChatMessage m) async {
    await bee.sendMessage(widget.nodeId, m.text);
  }

  Widget _composer() {
    return Container(
      decoration: const BoxDecoration(
        color: _panelDark,
        border: Border(top: BorderSide(color: _border)),
      ),
      padding: const EdgeInsets.fromLTRB(12, 8, 8, 12),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.end,
        children: [
          Expanded(
            child: TextField(
              controller: _input,
              style: const TextStyle(color: _text, fontSize: 13),
              minLines: 1,
              maxLines: 4,
              maxLength: msgTextMax, // soft guard; buildSendMsg enforces the UTF-8 byte cap
              textInputAction: TextInputAction.send,
              onSubmitted: (_) => _send(),
              decoration: const InputDecoration(
                hintText: 'Message',
                counterText: '',
                border: OutlineInputBorder(),
                isDense: true,
              ),
            ),
          ),
          const SizedBox(width: 6),
          IconButton(
            onPressed: _sending ? null : _send,
            icon: Icon(Icons.send, color: _sending ? _muted : _amber),
          ),
        ],
      ),
    );
  }
}

// ---- SETTINGS screen --------------------------------------------------------
// App/device meta only: device info + connection, an About readout, and a danger zone. The BEE
// config knobs moved to where they belong — beacon cadence → SWARM, recon sensors → RECON.
// NOT const (reads the mutable global `bee`).
const kAppVersion = '1.0.0'; // keep in sync with pubspec `version:`

class _SettingsScreen extends StatefulWidget {
  _SettingsScreen();
  @override
  State<_SettingsScreen> createState() => _SettingsScreenState();
}

class _SettingsScreenState extends State<_SettingsScreen> {
  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: bee,
      builder: (context, _) => Column(
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 12, 8, 0),
            child: _screenHeader(context,
                title: 'SETTINGS', subtitle: 'DEVICE // CONFIG // APP'),
          ),
          const SizedBox(height: 8),
          Expanded(
            child: ListView(
              padding: const EdgeInsets.fromLTRB(12, 0, 12, 24),
              children: [
                _sectionLabel('DEVICE & CONNECTION'),
                _deviceCard(context),
                const SizedBox(height: 18),
                _sectionLabel('APPEARANCE'),
                _appearanceCard(context),
                const SizedBox(height: 18),
                // CYT ROLLBACK (DEFCON): the DISCREET ALERTS toggle only gates shadow alert
                // delivery, which is hidden — so the whole ALERTS section is hidden with it.
                if (kShadowEnabled) ...[
                  _sectionLabel('ALERTS'),
                  _alertsCard(),
                  const SizedBox(height: 18),
                ],
                _sectionLabel('ABOUT & DIAGNOSTICS'),
                _aboutCard(),
                const SizedBox(height: 18),
                _sectionLabel('DANGER ZONE'),
                _dangerCard(context),
              ],
            ),
          ),
        ],
      ),
    );
  }

  Widget _sectionLabel(String s) => Padding(
        padding: const EdgeInsets.only(left: 4, bottom: 8),
        child: Text(s,
            style: const TextStyle(
                fontSize: 10.5, letterSpacing: 1.5, color: _muted)),
      );

  Widget _card(Widget child) => Container(
        decoration: BoxDecoration(
          color: _panel,
          border: Border.all(color: _border),
          borderRadius: BorderRadius.circular(10),
        ),
        padding: const EdgeInsets.all(14),
        child: child,
      );

  // ---- §1 Device & connection ----------------------------------------------
  Widget _deviceCard(BuildContext context) {
    final id = bee.myIdentity;
    final nodeHex = id == null
        ? '—'
        : 'BEE-${id.nodeId.toRadixString(16).padLeft(4, '0').toUpperCase()}';
    final batt = bee.batteryPct;
    return _card(Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Row(
          children: [
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(bee.connectedLabel,
                      style: const TextStyle(
                          color: _text, fontSize: 14, fontWeight: FontWeight.w700)),
                  const SizedBox(height: 2),
                  Text('$nodeHex${batt == null ? '' : ' · battery $batt%'}',
                      style: const TextStyle(color: _muted, fontSize: 11)),
                ],
              ),
            ),
            TextButton.icon(
              onPressed: bee.connectedId == null
                  ? null
                  : () => _renameBee(context, bee.connectedId!,
                      bee.nicknameFor(bee.connectedId!)),
              icon: const Icon(Icons.edit, size: 15, color: _amber),
              label: const Text('Rename',
                  style: TextStyle(color: _amber, fontSize: 12)),
            ),
          ],
        ),
        const SizedBox(height: 12),
        Row(
          children: [
            Expanded(
              child: OutlinedButton.icon(
                onPressed: id == null ? null : () => _showMyQrDialog(context, id),
                icon: const Icon(Icons.qr_code_2, size: 18),
                label: const Text('Show my QR'),
              ),
            ),
            const SizedBox(width: 10),
            Expanded(
              child: OutlinedButton.icon(
                style: OutlinedButton.styleFrom(foregroundColor: _red),
                onPressed: bee.disconnect,
                icon: const Icon(Icons.bluetooth_disabled, size: 18),
                label: const Text('Disconnect'),
              ),
            ),
          ],
        ),
        const SizedBox(height: 10),
        SizedBox(
          width: double.infinity,
          child: OutlinedButton.icon(
            style: OutlinedButton.styleFrom(foregroundColor: _red),
            onPressed:
                bee.connectedId == null ? null : () => _confirmRelease(context),
            icon: const Icon(Icons.lock_open, size: 18),
            label: const Text('Release BEE (unclaim)'),
          ),
        ),
      ],
    ));
  }

  // ---- §1a Appearance: the hive theme (palette / softness / backdrop) --------
  // Reads/writes the global `beeTheme`; QueenApp rebuilds the whole tree on change.
  Widget _appearanceCard(BuildContext context) {
    final active = beeTheme.palette;
    Widget chip(String label, bool on, VoidCallback onTap, {Color? swatch}) {
      final accent = active.accent;
      return GestureDetector(
        onTap: onTap,
        child: Container(
          margin: const EdgeInsets.only(right: 8, bottom: 8),
          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 8),
          decoration: BoxDecoration(
            color: on ? accent.withValues(alpha: 0.15) : Colors.transparent,
            border: Border.all(color: on ? accent : _border),
            borderRadius: BorderRadius.circular(20),
          ),
          child: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (swatch != null) ...[
                Container(
                    width: 11,
                    height: 11,
                    decoration: BoxDecoration(
                        color: swatch, shape: BoxShape.circle)),
                const SizedBox(width: 7),
              ],
              Text(label,
                  style: TextStyle(
                      fontSize: 11.5,
                      fontWeight: FontWeight.w700,
                      color: on ? accent : _muted)),
            ],
          ),
        ),
      );
    }

    Widget label(String s) => Padding(
          padding: const EdgeInsets.only(bottom: 6, top: 2),
          child: Text(s,
              style: const TextStyle(
                  fontSize: 9.5, letterSpacing: 1, color: _muted)),
        );

    return _card(Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        label('PALETTE'),
        Wrap(children: [
          for (final pal in beePalettes)
            chip(pal.name, pal.name == active.name,
                () => beeTheme.palette = pal,
                swatch: pal.accent),
        ]),
        const SizedBox(height: 8),
        label('CORNERS'),
        Wrap(children: [
          chip('Sharp', beeTheme.softness == BeeSoftness.sharp,
              () => beeTheme.softness = BeeSoftness.sharp),
          chip('Soft', beeTheme.softness == BeeSoftness.soft,
              () => beeTheme.softness = BeeSoftness.soft),
        ]),
        const SizedBox(height: 8),
        label('HONEYCOMB BACKDROP'),
        Wrap(children: [
          chip('Subtle', beeTheme.comb == CombDensity.subtle,
              () => beeTheme.comb = CombDensity.subtle),
          chip('Full ambient', beeTheme.comb == CombDensity.fullAmbient,
              () => beeTheme.comb = CombDensity.fullAmbient),
          chip('Hero only', beeTheme.comb == CombDensity.heroHomeOnly,
              () => beeTheme.comb = CombDensity.heroHomeOnly),
        ]),
      ],
    ));
  }

  // ---- §1b Alerts -------------------------------------------------------
  Widget _alertsCard() => _card(Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                const Text('DISCREET ALERTS',
                    style: TextStyle(
                        color: _text, fontSize: 13, fontWeight: FontWeight.w700)),
                const SizedBox(height: 4),
                const Text(
                    'Vibration only — no sound or screen wake, so reacting to an alert '
                    'does not tip off a tail.',
                    style: TextStyle(color: _muted, fontSize: 11, height: 1.4)),
              ],
            ),
          ),
          const SizedBox(width: 10),
          Switch(
            value: ShadowAlerts.instance.discreet,
            activeThumbColor: _amber,
            onChanged: (v) async {
              setState(() => ShadowAlerts.instance.discreet = v);
              // A failed write must degrade quietly, same posture as ShadowAlerts' own delivery
              // plumbing: the in-memory flag above is already updated, so this session's
              // behavior is correct either way — only persistence across a restart is at risk.
              try {
                final prefs = await SharedPreferences.getInstance();
                await prefs.setBool(_kDiscreetAlertsPref, v);
              } catch (_) {
                // Swallow — see rationale above.
              }
            },
          ),
        ],
      ));

  // ---- §2 About & diagnostics ----------------------------------------------
  Widget _aboutCard() {
    const fw = 'pure-IDF · recon';
    final m = bee.metrics;
    return _card(Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        _aboutRow('App version', kAppVersion),
        _aboutRow('Firmware', fw),
        _aboutRow('BLE stack', 'flutter_blue_plus 1.x · BSD'),
        _aboutRow('Uptime', m == null ? '—' : '${m.uptimeS}s'),
        _aboutRow('Free heap', m == null ? '—' : '${(m.freeHeap / 1024).round()} KB'),
        const SizedBox(height: 8),
        const Text(
            'Firmware version string isn’t exposed over BLE yet.',
            style: TextStyle(color: _dim, fontSize: 10, height: 1.4)),
        const SizedBox(height: 4),
        const SelectableText('github.com/hextacindustries/BEE',
            style: TextStyle(color: _dim, fontSize: 10, fontFamily: 'monospace')),
      ],
    ));
  }

  Widget _aboutRow(String k, String v) => Padding(
        padding: const EdgeInsets.symmetric(vertical: 3),
        child: Row(
          mainAxisAlignment: MainAxisAlignment.spaceBetween,
          children: [
            Text(k, style: const TextStyle(color: _muted, fontSize: 11.5)),
            Flexible(
              child: Text(v,
                  textAlign: TextAlign.right,
                  style: const TextStyle(color: _text, fontSize: 11.5)),
            ),
          ],
        ),
      );

  // ---- §3 Danger zone -------------------------------------------------------
  Widget _dangerCard(BuildContext context) {
    final n = bee.friends.length;
    return _card(Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        SizedBox(
          width: double.infinity,
          child: OutlinedButton.icon(
            style: OutlinedButton.styleFrom(
                foregroundColor: _red, side: const BorderSide(color: _red)),
            onPressed: n == 0 ? null : () => _confirmUnpairAll(context),
            icon: const Icon(Icons.link_off, size: 18),
            label: Text(
                n == 0 ? 'No swarm friends paired' : 'Unpair all swarm friends ($n)'),
          ),
        ),
        const SizedBox(height: 10),
        const Text(
            'Forget BLE bond: this app can’t remove the OS pairing. To fully re-pair, forget '
            '“BEE-XXXX” in the phone’s Bluetooth settings, then reconnect here.',
            style: TextStyle(color: _dim, fontSize: 10.5, height: 1.4)),
      ],
    ));
  }

  Future<void> _confirmUnpairAll(BuildContext context) async {
    final messenger = ScaffoldMessenger.of(context);
    final friends = List.of(bee.friends);
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: _panel,
        title: const Text('Unpair all friends?',
            style: TextStyle(color: _text, fontSize: 16)),
        content: Text(
            'Removes all ${friends.length} paired BEE(s) from this phone and tells the connected '
            'BEE to forget their keys. Re-pair anytime by scanning a QR.',
            style: const TextStyle(color: _muted, fontSize: 13)),
        actions: [
          TextButton(
              onPressed: () => Navigator.pop(ctx, false), child: const Text('Cancel')),
          FilledButton(
              style: FilledButton.styleFrom(
                  backgroundColor: _red, foregroundColor: _ink),
              onPressed: () => Navigator.pop(ctx, true),
              child: const Text('UNPAIR ALL')),
        ],
      ),
    );
    if (ok != true) return;
    for (final f in friends) {
      await bee.unpairFriend(f.nodeId);
    }
    messenger.showSnackBar(const SnackBar(content: Text('Unpaired all friends')));
  }
}
