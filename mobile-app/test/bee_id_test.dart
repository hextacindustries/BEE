// BeeId derives the stable 6-hex hardware code from either the advertised name
// ("BEE-XXXXXX") or, as a fallback, the last 3 bytes of the remoteId MAC.
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/protocol/gatt.dart';

void main() {
  group('BeeId.code', () {
    test('parses the advertised name', () {
      expect(BeeId.code(advName: 'BEE-38A496'), '38A496');
      expect(BeeId.code(advName: 'bee-38a496'), '38A496'); // upper-cased
      expect(BeeId.code(advName: 'BEE 38A496'), '38A496'); // space separator
      expect(BeeId.code(advName: 'BEE38A496'), '38A496'); // no separator
    });

    test('falls back to the last 3 MAC bytes', () {
      expect(BeeId.code(id: 'DC:B4:D9:38:A4:96'), '38A496');
      expect(BeeId.code(id: 'dc-b4-d9-38-a5-24'), '38A524');
    });

    test('prefers the advertised name over the MAC when both are present', () {
      expect(BeeId.code(advName: 'BEE-AABBCC', id: 'DC:B4:D9:38:A4:96'), 'AABBCC');
    });

    test('ignores a non-BEE advertised name and uses the MAC', () {
      expect(BeeId.code(advName: 'SomeoneElse', id: 'DC:B4:D9:38:A4:96'), '38A496');
    });

    test('degrades gracefully with no usable input', () {
      expect(BeeId.code(), '??????');
      expect(BeeId.code(advName: 'BEE', id: 'X'), '??????');
    });

    test('label wraps the code', () {
      expect(BeeId.label(advName: 'BEE-38A496'), 'BEE-38A496');
      expect(BeeId.label(id: 'DC:B4:D9:38:A4:96'), 'BEE-38A496');
    });
  });
}
