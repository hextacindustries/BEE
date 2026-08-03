// BEE-themed name wordlist + collision-avoiding picker. Pure Dart (injectable RNG) so it
// unit-tests without Flutter. On a first successful bond the app auto-assigns an unused name
// from here and writes it to the BEE via CMD_SET_NAME; the BEE persists it and the swarm sees
// it. Names are ≤20 UTF-8 bytes to stay within the adv-name / TLV_NAME bound.
import 'dart:math';

/// 240 bee-themed names — every one traces to a bee, wasp, the hive, honey/wax, forage, a bee
/// species, or a bee's job, and most lean into the pun (Beeatrix, Buzzaldrin, Stingularity). The
/// hive jobs (Forager, Scout, Sentry, Guardbee) + aggressive ones (Stinger, Dronefang, Beezooka)
/// carry the tactical edge. Unique, ≤20 bytes each. Order is not significant (the picker is random).
const List<String> kBeeNames = [
  // Bee- puns (names, words, moods)
  'Beeatrix', 'Beeyonce', 'Beethoven', 'Beearthur', 'Beezus', 'Beelzebuzz', 'Beezelbub',
  'Beehemoth', 'Beelieve', 'Beehold', 'Beeloved', 'Beelieber', 'Beenadette', 'Beelinda',
  'Beetrice', 'Beequliar', 'Beelicious', 'Beetitude', 'Beenjamin', 'Beeronica', 'Beethany',
  'Beezley', 'Beediva', 'Beewitched', 'Beedazzled', 'Beefriend', 'Beeguile', 'Beequeath',
  'Beewilder', 'Beebop', 'Beeatnik', 'Beekini', 'Beegonia', 'Beeziness', 'Beenie', 'Beeper',
  'Beemoji', 'Beeglow', 'Beehappy', 'Beecalm', 'Beemine', 'Beefuddle', 'Beespoke', 'Beestie',
  'Beelated', 'Beeswarm', 'Beebo', 'Beewise',
  // Buzz- puns
  'Buzzby', 'Buzzsaw', 'Buzzkill', 'Buzzworthy', 'Buzzard', 'Buzzcut', 'Buzzington',
  'Buzzlightyear', 'Buzzaldrin', 'Buzzinga', 'Abuzz', 'Buzzwick', 'Buzzquake', 'Buzznado',
  'Buzzman', 'Buzzworth', 'Buzzette', 'Buzzo', 'Buzzmo', 'Buzzell', 'Buzzly', 'Buzzbomb',
  'Buzzberg', 'Buzzwig',
  // Sting- puns
  'Stinger', 'Stingsworth', 'Stingularity', 'Stingerbell', 'Stingelina', 'Stingatron',
  'Stingsalot', 'Stinginator', 'Stingray', 'Stingo', 'Stingston', 'Stingmund',
  // Hive- puns
  'Hivemind', 'Hivefive', 'Hiveworth', 'Overhive', 'Hivemaster', 'Hivey', 'Hiveling',
  'Hivenberg', 'Hivan', 'Hivetopia', 'Hiveheart', 'Hiveaway',
  // Honey- puns
  'Honeycomb', 'Honeydew', 'Honeybun', 'Honeypot', 'Honeymoon', 'Honeydipper', 'Honeyglow',
  'Honeysuckle', 'Honeybee', 'Honeydrip', 'Honeybunch', 'Honeyworth', 'Honeycomber', 'Honeytrap',
  'Honeymuffin', 'Honeypie', 'Honeydoodle', 'Honeycrisp', 'Honeyboo', 'Honeydrop',
  // Comb / Wax puns
  'Combsworth', 'Combtooth', 'Combover', 'Combalot', 'Combrade', 'Combat', 'Combmander', 'Combo',
  'Waxwing', 'Waxseal', 'Waxworth', 'Waxman', 'Waxwell', 'Waxton', 'Waxine', 'Waxidermy',
  // Drone / Queen / Swarm / Bumble puns
  'Drone', 'Dronefang', 'Droney', 'Droneranger', 'Dronathan', 'Dronacus', 'Dronington',
  'Dronestar', 'Queenie', 'Queenbee', 'Queenpin', 'Queenerva', 'Queenpire', 'Queendom', 'Swarmy',
  'Swarmageddon', 'Swarmtrooper', 'Swarmando', 'Swarminator', 'Swarmster', 'Swarmwave', 'Bumble',
  'Bumblebee', 'Bumbleton', 'Bumbledore', 'Bumbleweed', 'Bumblina', 'Bumblewick',
  // tactical bee puns
  'Ironbee', 'Beecon', 'Beetallion', 'Beegade', 'Beezooka', 'Beelistic', 'Beesiege', 'Beefender',
  'Beerserker', 'Beetdown', 'Beefense', 'Beespionage', 'Beengeance', 'Beefiant', 'Beetreat',
  'Beehazard',
  // real bee terms — anatomy, species, roles
  'Mandible', 'Thorax', 'Ocelli', 'Proboscis', 'Antenna', 'Chitin', 'Abdomen', 'Apis',
  'Mellifera', 'Bombus', 'Vespa', 'Hornet', 'Yellowjack', 'Carpenter', 'Mason', 'Leafcutter',
  'Digger', 'Miner', 'Andrena', 'Forager', 'Scout', 'Sentry', 'Guardbee', 'Nursebee', 'Fanner',
  'Broodling', 'Waggler', 'Apiary', 'Skep', 'Propolis', 'Royal', 'Nectar',
  // forage / flowers (what a bee lives for)
  'Clover', 'Thistle', 'Bramble', 'Foxglove', 'Blossom', 'Lavender', 'Marigold', 'Daisy',
  'Dandelion', 'Poppy', 'Petunia', 'Buttercup', 'Sunflower', 'Bluebell', 'Snapdragon', 'Meadow',
  'Primrose', 'Crocus', 'Aster', 'Zinnia', 'Borage', 'Heather', 'Goldenrod', 'Nettle',
  // fuzzy / misc
  'Fuzz', 'Fuzzbucket', 'Fuzzball', 'Fuzzington', 'Stripes', 'Zzzip', 'Bizzy', 'Pollenator',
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
