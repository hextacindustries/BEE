// PROJECT BEE — SHADOW tab: devices whose persistence across time/location suggests they may
// be shadowing the operator (mod/persist on the firmware side). Read-only view over
// `bee.shadows`; no filtering/sorting controls beyond what the brief specifies.
//
// Palette note: main.dart's `_bg`/`_panel`/... constants are library-private (Dart privacy is
// per-file, not per-package), so they aren't importable here. This screen intentionally lives
// in its own file (to keep main.dart from growing further), so the small set of colours it
// needs is duplicated below rather than exported out of main.dart — the smallest change that
// keeps main.dart's diff to just the nav item + route. Keep these in sync with main.dart's
// palette if it ever changes.
import 'package:flutter/material.dart';

import '../models/observation.dart';
import '../main.dart' show bee;

const _bg = Color(0xFF0A0B08);
const _amber = Color(0xFFF0B90B);
const _text = Color(0xFFE9E6D6);
const _muted = Color(0xFF6B7263);
const _panel = Color(0xFF12140D);
const _panelDark = Color(0xFF0D0F09);
const _border = Color(0xFF262A1C);
const _orange = Color(0xFFFF9F5B);
const _red = Color(0xFFFF6B6B);

class ShadowScreen extends StatelessWidget {
  const ShadowScreen({super.key});

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      backgroundColor: _bg,
      appBar: AppBar(
        backgroundColor: _panelDark,
        foregroundColor: _amber,
        title: const Text('◉  SHADOW',
            style: TextStyle(
                fontSize: 14, fontWeight: FontWeight.w800, letterSpacing: 1)),
      ),
      body: ListenableBuilder(
        listenable: bee,
        builder: (context, _) {
          final shadows = bee.shadows;
          if (shadows.isEmpty) {
            return const Center(
              child: Padding(
                padding: EdgeInsets.all(32),
                child: Text(
                  'Nothing shadowing you.\n\nFlags trackers and stable-ID devices that linger '
                  'across places. A modern phone that randomizes its address may not be caught.',
                  textAlign: TextAlign.center,
                  style: TextStyle(fontSize: 11.5, height: 1.6, color: _muted),
                ),
              ),
            );
          }

          // Headline = tier-flagged (stable/tracker) devices, worth surfacing individually.
          // Everything else is tier-3 ambient noise, collapsed behind one expandable header.
          final headline = shadows.where((o) => o.shadowIsHeadline).toList()
            ..sort((a, b) => (b.shadowScore ?? 0).compareTo(a.shadowScore ?? 0));
          final ambient = shadows.where((o) => !o.shadowIsHeadline).toList();
          final peak = shadows.fold<int>(
              0, (m, o) => (o.shadowScore ?? 0) > m ? (o.shadowScore ?? 0) : m);

          return ListView(
            padding: const EdgeInsets.fromLTRB(14, 12, 14, 20),
            children: [
              Row(
                children: [
                  Expanded(child: _summary('TRACKED', '${shadows.length}', _text)),
                  const SizedBox(width: 10),
                  Expanded(child: _summary('HEADLINE', '${headline.length}', _red)),
                  const SizedBox(width: 10),
                  Expanded(child: _summary('PEAK', '$peak', _amber)),
                ],
              ),
              const SizedBox(height: 16),
              for (final o in headline) _ShadowCard(o),
              if (ambient.isNotEmpty) _AmbientSection(ambient),
            ],
          );
        },
      ),
    );
  }

  static Widget _summary(String label, String value, Color c) => Container(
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
}

// One headline shadow: tracker rows read red, stable-id rows read amber. Score bar is the
// firmware's 0..255 persistence score rendered as a fraction of its max.
class _ShadowCard extends StatelessWidget {
  final Observation o;
  const _ShadowCard(this.o);

  Color get _tint => o.tier == PersistTier.tracker ? _red : _orange;

  @override
  Widget build(BuildContext context) {
    final score = o.shadowScore ?? 0;
    final windows = o.shadowWindows ?? 0;
    final locations = o.shadowLocations ?? 0;
    final tint = _tint;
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
                child: Text(o.shadowHeadline,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                        fontSize: 12.5,
                        fontWeight: FontWeight.w800,
                        letterSpacing: 0.5,
                        color: tint)),
              ),
              const SizedBox(width: 7),
              _tierBadge(o.tierBadge, tint),
            ],
          ),
          const SizedBox(height: 8),
          Row(
            children: [
              SizedBox(
                width: 30,
                child: Text('$score',
                    textAlign: TextAlign.right,
                    style: TextStyle(
                        fontSize: 12, fontWeight: FontWeight.w800, color: tint)),
              ),
              const SizedBox(width: 6),
              Expanded(
                child: Container(
                  height: 4,
                  decoration: BoxDecoration(
                      color: _border, borderRadius: BorderRadius.circular(2)),
                  child: FractionallySizedBox(
                    alignment: Alignment.centerLeft,
                    widthFactor: (score / 255).clamp(0, 1).toDouble(),
                    child: Container(
                        decoration: BoxDecoration(
                            color: tint, borderRadius: BorderRadius.circular(2))),
                  ),
                ),
              ),
            ],
          ),
          const SizedBox(height: 7),
          Text(
              'seen $windows window${windows == 1 ? '' : 's'} · '
              '$locations location${locations == 1 ? '' : 's'} · peak ${o.rssi} dBm',
              style: const TextStyle(
                  fontSize: 9.5,
                  letterSpacing: 0.3,
                  color: _muted,
                  fontFeatures: [FontFeature.tabularFigures()])),
          const SizedBox(height: 6),
          Text('device ${o.macString}',
              style: const TextStyle(
                  fontSize: 9.5,
                  letterSpacing: 0.5,
                  color: _muted,
                  fontFeatures: [FontFeature.tabularFigures()])),
        ],
      ),
    );
  }

  Widget _tierBadge(String text, Color c) => Container(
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

// Tier-3 (randomized) rows collapsed behind one muted expandable header — reuses the collapse
// pattern from _AlertsDashboard._categoryCard in main.dart, but this section owns its own tiny
// bit of expand/collapse state, kept local so ShadowScreen itself can stay a StatelessWidget.
class _AmbientSection extends StatefulWidget {
  final List<Observation> ambient;
  const _AmbientSection(this.ambient);

  @override
  State<_AmbientSection> createState() => _AmbientSectionState();
}

class _AmbientSectionState extends State<_AmbientSection> {
  bool _open = false;

  @override
  Widget build(BuildContext context) {
    final entries = widget.ambient;
    return Container(
      margin: const EdgeInsets.only(bottom: 10),
      decoration: BoxDecoration(
        color: _panel,
        border: Border.all(color: _border),
        borderRadius: BorderRadius.circular(8),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          InkWell(
            onTap: () => setState(() => _open = !_open),
            child: Padding(
              padding: const EdgeInsets.fromLTRB(13, 11, 11, 11),
              child: Row(
                children: [
                  Text('AMBIENT (RANDOMIZED) ×${entries.length}',
                      style: const TextStyle(
                          fontSize: 10.5,
                          letterSpacing: 0.8,
                          fontWeight: FontWeight.w700,
                          color: _muted)),
                  const Spacer(),
                  Icon(_open ? Icons.expand_less : Icons.expand_more,
                      size: 18, color: _muted),
                ],
              ),
            ),
          ),
          if (_open)
            Padding(
              padding: const EdgeInsets.fromLTRB(10, 0, 10, 8),
              child: Column(
                children: [
                  for (final o in entries)
                    Padding(
                      padding: const EdgeInsets.symmetric(vertical: 4),
                      child: Row(
                        children: [
                          Expanded(
                            child: Text(o.macString,
                                style: const TextStyle(
                                    fontSize: 10.5,
                                    color: _muted,
                                    fontFeatures: [FontFeature.tabularFigures()])),
                          ),
                          Text('${o.rssi} dBm',
                              style: const TextStyle(fontSize: 10.5, color: _muted)),
                        ],
                      ),
                    ),
                ],
              ),
            ),
        ],
      ),
    );
  }
}
