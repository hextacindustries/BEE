// ScanStream chunk framing — mirrors flush_chunk() in ble_bridge.cpp (§7.2).
// Each notification is: flags(u8) seq(u8) total_chunks(u16 LE) crc16(u16 LE) TLV-area.
// total_chunks == 0xFFFF means a free-running stream of unknown length (the MVP mode).
// The CRC is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over the TLV area only.
import 'dart:typed_data';
import 'tlv.dart';

/// CRC-16/CCITT-FALSE — identical to crc16() in ble_bridge.cpp.
int crc16Ccitt(Uint8List data, [int start = 0, int? end]) {
  end ??= data.length;
  var c = 0xFFFF;
  for (var i = start; i < end; i++) {
    c ^= data[i] << 8;
    for (var b = 0; b < 8; b++) {
      c = (c & 0x8000) != 0 ? ((c << 1) ^ 0x1021) : (c << 1);
      c &= 0xFFFF;
    }
  }
  return c;
}

class ChunkResult {
  final int flags;
  final int seq;
  final int totalChunks; // 0xFFFF = streaming/unknown
  final bool crcOk;
  final TlvBatch batch; // decoded records (empty if crc failed)
  const ChunkResult({
    required this.flags,
    required this.seq,
    required this.totalChunks,
    required this.crcOk,
    required this.batch,
  });

  bool get isStreaming => totalChunks == 0xFFFF;
}

/// Parse one ScanStream notification. Returns null if the frame is too short to hold a
/// header. On CRC mismatch the batch is empty and [ChunkResult.crcOk] is false so the
/// caller can count/drop it rather than surfacing corrupt records.
ChunkResult? parseChunk(Uint8List frame) {
  if (frame.length < 6) return null;
  final flags = frame[0];
  final seq = frame[1];
  final total = frame[2] | (frame[3] << 8);
  final crc = frame[4] | (frame[5] << 8);
  final area = Uint8List.sublistView(frame, 6);
  final crcOk = crc16Ccitt(area) == crc;
  return ChunkResult(
    flags: flags,
    seq: seq,
    totalChunks: total,
    crcOk: crcOk,
    batch: crcOk ? decodeTlvArea(area) : const TlvBatch([], [], []),
  );
}
