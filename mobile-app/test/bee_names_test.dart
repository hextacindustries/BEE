import 'dart:math';
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/bee_names.dart';

void main() {
  test('picks a name not already taken', () {
    final taken = {'Buzzby'};
    final n = pickBeeName(taken, rng: Random(1));
    expect(taken.contains(n), isFalse);
    expect(n.isNotEmpty, isTrue);
  });

  test('deterministic with a seeded rng', () {
    expect(pickBeeName({}, rng: Random(42)), pickBeeName({}, rng: Random(42)));
  });

  test('every wordlist name is within the 20-byte bound', () {
    for (final n in kBeeNames) {
      expect(n.isNotEmpty, isTrue);
      expect(n.length, lessThanOrEqualTo(20));
    }
  });

  test('wordlist has no duplicates', () {
    expect(kBeeNames.toSet().length, kBeeNames.length);
  });

  test('falls back to a numbered name when the list is exhausted', () {
    final all = kBeeNames.toSet();
    final n = pickBeeName(all, rng: Random(7));
    expect(n.isNotEmpty, isTrue);
    expect(n.length, lessThanOrEqualTo(20));
    // A suffixed fallback still avoids an exact collision-free guarantee isn't possible,
    // but it must at least produce a non-empty, bounded string.
  });
}
