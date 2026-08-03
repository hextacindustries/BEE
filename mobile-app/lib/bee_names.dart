// BEE-themed name wordlist + collision-avoiding picker. Pure Dart (injectable RNG) so it
// unit-tests without Flutter. On a first successful bond the app auto-assigns an unused name
// from here and writes it to the BEE via CMD_SET_NAME; the BEE persists it and the swarm sees
// it. Names are ≤20 UTF-8 bytes to stay within the adv-name / TLV_NAME bound.
import 'dart:math';

/// ~60 BEE / hive / tactical-flavored names. Kept unique and ≤20 bytes each. Order is not
/// significant (the picker chooses at random among the unused ones).
const List<String> kBeeNames = [
  'Buzzby', 'Stinger', 'Dronefang', 'Waxwing', 'Combsworth', 'Queenie',
  'Nectar', 'Pollen', 'Hivemind', 'Beezle', 'Honeycomb', 'Apis', 'Drizzle',
  'Buzzsaw', 'Vespa', 'Royal', 'Swarmy', 'Bumble', 'Zzzip', 'Beacon',
  'Waxseal', 'Combtooth', 'Sable', 'Amber', 'Goldie', 'Wintermute', 'Jetstream',
  'Hornet', 'Waspish', 'Yellowjack', 'Mandible', 'Thorax', 'Chitin', 'Ocelli',
  'Forager', 'Scout', 'Sentry', 'Warden', 'Reaper', 'Vigil', 'Talon',
  'Ripcord', 'Overwatch', 'Nightwing', 'Ironbee', 'Cinder', 'Ember', 'Ash',
  'Vertex', 'Apex', 'Zephyr', 'Cobalt', 'Onyx', 'Static', 'Relay',
  'Beeline', 'Waggle', 'Meadow', 'Clover', 'Thistle',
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
