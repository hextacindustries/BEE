// BEE-themed name wordlist + collision-avoiding picker. Pure Dart (injectable RNG) so it
// unit-tests without Flutter. On a first successful bond the app auto-assigns an unused name
// from here and writes it to the BEE via CMD_SET_NAME; the BEE persists it and the swarm sees
// it. Names are ≤20 UTF-8 bytes to stay within the adv-name / TLV_NAME bound.
import 'dart:math';

/// 60 genuinely bee-themed names — every one traces to a bee, wasp, the hive, honey/wax,
/// forage, a bee species, or a bee's job. The soldier-bee jobs (Scout, Sentry, Forager, Drone)
/// carry the tactical edge honestly; the aggressive ones (Stinger, Dronefang, Buzzsaw, Hornet)
/// carry the menace. Unique, ≤20 bytes each. Order is not significant (the picker is random).
const List<String> kBeeNames = [
  // playful / classic bee
  'Buzzby', 'Beezle', 'Bumble', 'Swarmy', 'Zzzip', 'Stripes', 'Buzzsaw', 'Queenie',
  // aggressive: stingers, fangs, wasps
  'Stinger', 'Dronefang', 'Hornet', 'Waspish', 'Yellowjack', 'Vespa', 'Ironbee',
  // anatomy
  'Mandible', 'Thorax', 'Chitin', 'Ocelli', 'Proboscis', 'Antenna', 'Waxwing',
  // species / genus
  'Apis', 'Mellifera', 'Bombus', 'Carpenter', 'Mason', 'Leafcutter', 'Digger',
  // hive / wax / honey
  'Hivemind', 'Honeycomb', 'Combsworth', 'Combtooth', 'Waxseal', 'Beeswax',
  'Propolis', 'Apiary', 'Skep', 'Royal', 'Amber', 'Goldie', 'Honeydew', 'Nectar',
  // roles (the tactical crew — real jobs in the hive)
  'Forager', 'Scout', 'Sentry', 'Guardbee', 'Nursebee', 'Fanner', 'Drone', 'Broodling',
  // forage / flowers / behavior
  'Pollen', 'Beeline', 'Waggle', 'Meadow', 'Clover', 'Thistle', 'Bramble', 'Foxglove',
  'Blossom',
];

/// Return a name not in [taken]. When the whole list is exhausted, appends a numeric suffix
/// to a random base (still ≤20 bytes). [rng] is injectable for deterministic tests.
String pickBeeName(Set<String> taken, {Random? rng}) {
  final r = rng ?? Random();
  final free = kBeeNames.where((n) => !taken.contains(n)).toList();
  if (free.isNotEmpty) return free[r.nextInt(free.length)];
  final base = kBeeNames[r.nextInt(kBeeNames.length)];
  // Clamp so base + "-NN" stays within 20 bytes.
  final trimmed = base.length > 17 ? base.substring(0, 17) : base;
  return '$trimmed-${r.nextInt(99) + 1}';
}
