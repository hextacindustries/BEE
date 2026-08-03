import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/protocol/wire.dart';
import 'package:bee_queen/protocol/tlv.dart';

void main() {
  group('buildSetName', () {
    test('lays out {op:u16, len:u8, utf8}', () {
      final b = buildSetName('Buzzby');
      expect(b[0], 0x60); // CMD_SET_NAME low byte
      expect(b[1], 0x00); // high byte
      expect(b[2], 6); // name_len
      expect(String.fromCharCodes(b.sublist(3)), 'Buzzby');
    });

    test('clamps to 20 bytes', () {
      final b = buildSetName('ABCDEFGHIJKLMNOPQRSTU'); // 21 chars
      expect(b[2], 20);
      expect(b.length, 3 + 20);
    });
  });

  group('TLV_NAME decode', () {
    // Build the record the way tlv.cpp does: [0x21][len][node_lo][node_hi][name_len][name..]
    Uint8List frame(int node, String name) {
      final nb = name.codeUnits;
      final b = BytesBuilder();
      b.addByte(TlvType.name);
      b.addByte(3 + nb.length);
      b.addByte(node & 0xFF);
      b.addByte(node >> 8);
      b.addByte(nb.length);
      b.add(nb);
      return b.toBytes();
    }

    test('round-trips node_id + name', () {
      final r = decodeTlv(frame(0xBEEF, 'Buzzby'), 0);
      expect(r.consumed, 2 + 3 + 6);
      expect(r.name, isNotNull);
      expect(r.name!.nodeId, 0xBEEF);
      expect(r.name!.name, 'Buzzby');
    });

    test('decodeTlvArea collects names', () {
      final area = frame(7, 'Stinger');
      final batch = decodeTlvArea(area);
      expect(batch.names.length, 1);
      expect(batch.names.first.nodeId, 7);
      expect(batch.names.first.name, 'Stinger');
    });

    test('short-but-framed name record is skipped, not fatal', () {
      // len says 3 but claims 5 name bytes that aren't there → skip, keep parsing.
      final buf = Uint8List.fromList([TlvType.name, 3, 0x01, 0x00, 5]);
      final r = decodeTlv(buf, 0);
      expect(r.consumed, 2 + 3);
      expect(r.name, isNull);
    });
  });
}
