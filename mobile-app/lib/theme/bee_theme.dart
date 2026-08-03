import 'package:flutter/widgets.dart';

/// The "BEE Queen" hive design language, ported from the Claude Design comp
/// (BEE Queen.dc.html). One [BeePalette] carries every themed colour; three
/// named palettes ship, switchable at runtime via [BeeThemeController].
///
/// Only the shared chrome (app background, bottom nav, header) and the HIVE
/// screen read this today — the other tabs still use the legacy const colours
/// in main.dart and get migrated in a later pass.
@immutable
class BeePalette {
  final String name;
  final Color bg, panel, panel2, border, borderFaint;
  final Color text, muted, dim, accent, accent2;
  final Color green, orange, blue, red, slate, feed, navBg;
  // Vertical scrim laid over the honeycomb backdrop (top → 42% → bottom).
  final Color scrimTop, scrimMid, scrimBot;
  // Backdrop image opacity used by the "Full ambient" density.
  final double combDefault;

  const BeePalette({
    required this.name,
    required this.bg,
    required this.panel,
    required this.panel2,
    required this.border,
    required this.borderFaint,
    required this.text,
    required this.muted,
    required this.dim,
    required this.accent,
    required this.accent2,
    required this.green,
    required this.orange,
    required this.blue,
    required this.red,
    required this.slate,
    required this.feed,
    required this.navBg,
    required this.scrimTop,
    required this.scrimMid,
    required this.scrimBot,
    required this.combDefault,
  });

  /// Mood name (matching VpetMood labels) → its themed colour.
  Color mood(String m) {
    switch (m.toUpperCase()) {
      case 'CALM':
        return green;
      case 'ALERT':
        return accent;
      case 'CURIOUS':
        return blue;
      case 'AGITATED':
        return orange;
      case 'FIERCE':
        return red;
      case 'DORMANT':
      default:
        return slate;
    }
  }
}

const beeAmberTerminal = BeePalette(
  name: 'Amber Terminal',
  bg: Color(0xFF140F09),
  panel: Color(0xFF1C1610),
  panel2: Color(0xFF161009),
  border: Color(0xFF352A19),
  borderFaint: Color(0xFF241C11),
  text: Color(0xFFF2E8D2),
  muted: Color(0xFF9C8C6E),
  dim: Color(0xFFC99A3A),
  accent: Color(0xFFF5B301),
  accent2: Color(0xFFFFCE52),
  green: Color(0xFF86E08C),
  orange: Color(0xFFFF9F5B),
  blue: Color(0xFF8EC7FF),
  red: Color(0xFFFF7A6B),
  slate: Color(0xFF8B8778),
  feed: Color(0xFFB79A6A),
  navBg: Color(0xFF120C05),
  scrimTop: Color.fromRGBO(20, 15, 9, 0.50),
  scrimMid: Color.fromRGBO(20, 15, 9, 0.66),
  scrimBot: Color.fromRGBO(16, 11, 6, 0.90),
  combDefault: 0.24,
);

const beeHiveGlow = BeePalette(
  name: 'Hive Glow',
  bg: Color(0xFF1A1207),
  panel: Color(0xFF241A0C),
  panel2: Color(0xFF1D1509),
  border: Color(0xFF43331A),
  borderFaint: Color(0xFF2C2211),
  text: Color(0xFFF6ECD6),
  muted: Color(0xFFAC9A72),
  dim: Color(0xFFE0A93A),
  accent: Color(0xFFFFB300),
  accent2: Color(0xFFFFD35C),
  green: Color(0xFF8CE892),
  orange: Color(0xFFFFA766),
  blue: Color(0xFF95CBFF),
  red: Color(0xFFFF7E6E),
  slate: Color(0xFF948F7D),
  feed: Color(0xFFC6A968),
  navBg: Color(0xFF160F06),
  scrimTop: Color.fromRGBO(26, 18, 7, 0.40),
  scrimMid: Color.fromRGBO(26, 18, 7, 0.58),
  scrimBot: Color.fromRGBO(20, 13, 5, 0.86),
  combDefault: 0.38,
);

const beeGoldenComb = BeePalette(
  name: 'Golden Comb',
  bg: Color(0xFF241708),
  panel: Color(0xFF33240F),
  panel2: Color(0xFF2A1D0C),
  border: Color(0xFF54401D),
  borderFaint: Color(0xFF3A2C14),
  text: Color(0xFFFCF3DE),
  muted: Color(0xFFB8A57C),
  dim: Color(0xFFF0B840),
  accent: Color(0xFFFFC01E),
  accent2: Color(0xFFFFDA6A),
  green: Color(0xFF93EE99),
  orange: Color(0xFFFFB070),
  blue: Color(0xFF9CD0FF),
  red: Color(0xFFFF836F),
  slate: Color(0xFF9C977F),
  feed: Color(0xFFD4B871),
  navBg: Color(0xFF1E1408),
  scrimTop: Color.fromRGBO(36, 23, 8, 0.32),
  scrimMid: Color.fromRGBO(36, 23, 8, 0.52),
  scrimBot: Color.fromRGBO(27, 17, 6, 0.82),
  combDefault: 0.50,
);

const beePalettes = <BeePalette>[beeAmberTerminal, beeHiveGlow, beeGoldenComb];

enum BeeSoftness { sharp, soft }

/// Honeycomb backdrop density (comp: "combBackdrop" prop).
enum CombDensity { subtle, fullAmbient, heroHomeOnly }

/// Holds the active theme selection. A single global instance ([beeTheme] in
/// main.dart) mirrors the existing global `bee` model pattern. Selection is
/// in-memory for now (resets on restart) — persistence can come later.
class BeeThemeController extends ChangeNotifier {
  BeePalette _palette;
  BeeSoftness _softness;
  CombDensity _comb;

  BeeThemeController({
    this._palette = beeHiveGlow,
    this._softness = BeeSoftness.soft,
    this._comb = CombDensity.fullAmbient,
  });

  BeePalette get palette => _palette;
  BeeSoftness get softness => _softness;
  CombDensity get comb => _comb;

  set palette(BeePalette p) {
    if (p.name == _palette.name) return;
    _palette = p;
    notifyListeners();
  }

  set softness(BeeSoftness s) {
    if (s == _softness) return;
    _softness = s;
    notifyListeners();
  }

  set comb(CombDensity c) {
    if (c == _comb) return;
    _comb = c;
    notifyListeners();
  }

  // Corner radii (comp: --r / --r-lg), driven by softness. Pill is constant.
  double get r => _softness == BeeSoftness.soft ? 14 : 6;
  double get rLg => _softness == BeeSoftness.soft ? 18 : 10;
  double get pill => 22;

  /// Opacity of the honeycomb backdrop image behind every screen.
  double get combOpacity {
    switch (_comb) {
      case CombDensity.subtle:
        return 0.16;
      case CombDensity.fullAmbient:
        return _palette.combDefault;
      case CombDensity.heroHomeOnly:
        return 0.08;
    }
  }
}

/// Exposes [BeeThemeController] to the widget tree and rebuilds dependents when
/// the selection changes. Read with `BeeTheme.of(context)`.
class BeeTheme extends InheritedNotifier<BeeThemeController> {
  const BeeTheme(
      {super.key, required BeeThemeController controller, required super.child})
      : super(notifier: controller);

  static BeeThemeController of(BuildContext context) {
    final w = context.dependOnInheritedWidgetOfExactType<BeeTheme>();
    assert(w != null, 'BeeTheme.of() called with no BeeTheme ancestor');
    return w!.notifier!;
  }

  /// Convenience for the common case of just needing the colours.
  static BeePalette palette(BuildContext context) => of(context).palette;
}
