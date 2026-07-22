// Directed messaging wire mirror (MVP #8, phase M1) — MIRRORS the firmware Messaging BLE
// characteristics byte-for-byte. AUTHORITATIVE on the firmware side (proto/msg.h for the mesh
// frame; ble_bridge for these char bodies). All multi-byte fields are little-endian, UTF-8 text.
//
// The phone never sees the mesh MT_MSG frame or any ciphertext: the BEE owns the X25519 key and
// does the sealing/opening. The phone only reads Identity (for QR), writes AddFriend + SendMsg,
// and receives already-decrypted inbound text on MsgStream.
import 'dart:convert';
import 'dart:typed_data';

/// Max plaintext bytes a single message may carry — mirrors MSG_TEXT_MAX in proto/msg.h.
/// (UTF-8 byte length, not characters.) Longer text must be rejected/truncated by the UI.
const int msgTextMax = 160;

const int _pubkeyLen = 32; // X25519 public key (CRYPTO_X25519_LEN)

/// A BEE's advertised messaging identity, read from `chrIdentity` — encoded as a QR for pairing.
/// Layout: `node_id(u16) pubkey[32]` = 34 bytes.
class BeeIdentity {
  final int nodeId; // == gossip origin_id (STA-MAC low 16 bits)
  final Uint8List pubkey; // 32-byte X25519 public key

  const BeeIdentity({required this.nodeId, required this.pubkey});

  /// Parse the 34-byte Identity characteristic. Returns null on a runt/oversize frame.
  static BeeIdentity? parse(Uint8List b) {
    if (b.length < 2 + _pubkeyLen) return null;
    final nodeId = b[0] | (b[1] << 8);
    return BeeIdentity(nodeId: nodeId, pubkey: Uint8List.sublistView(b, 2, 2 + _pubkeyLen));
  }

  /// The bytes an AddFriend write carries to teach a *peer* BEE about this identity — same
  /// `node_id(u16) pubkey[32]` layout the Identity read produces.
  Uint8List toWire() => buildAddFriend(nodeId: nodeId, pubkey: pubkey);

  /// Versioned, URL-safe string for the pairing QR: `BEE1:<base64url(node_id(u16) pubkey[32])>`
  /// (34 payload bytes → 46 base64url chars, padding stripped). The prefix versions the scheme
  /// and lets the scanner reject non-BEE codes. This is a phone-side transport of [toWire] — the
  /// bytes are identical to what an AddFriend write carries.
  static const _qrPrefix = 'BEE1:';

  String qrEncode() {
    final b = Uint8List(2 + _pubkeyLen);
    b[0] = nodeId & 0xFF;
    b[1] = (nodeId >> 8) & 0xFF;
    b.setRange(2, 2 + _pubkeyLen, pubkey);
    return _qrPrefix + base64Url.encode(b).replaceAll('=', '');
  }

  /// Parse a scanned pairing QR. Returns null on a wrong/missing prefix, bad base64, or a payload
  /// that isn't exactly `node_id(u16) pubkey[32]` — so a stray QR from the wild is rejected cleanly.
  static BeeIdentity? qrDecode(String s) {
    final t = s.trim();
    if (!t.startsWith(_qrPrefix)) return null;
    var b64 = t.substring(_qrPrefix.length);
    b64 += '=' * ((4 - b64.length % 4) % 4); // re-pad for the strict decoder
    Uint8List bytes;
    try {
      bytes = base64Url.decode(b64);
    } catch (_) {
      return null;
    }
    if (bytes.length != 2 + _pubkeyLen) return null;
    return parse(bytes);
  }
}

/// Delivery-receipt states pushed on `chrMsgStatus` — mirrors MSG_STATE_* in ble_bridge (M6).
class MsgState {
  MsgState._();
  static const int delivered = 0x00; // recipient BEE accepted it (delivered to its phone or SD-queued)
  static const int failed = 0x01; //    no ACK after the sender's retries (or not-a-friend/seal fail)
}

/// A delivery receipt for a message *we* sent, pushed on `chrMsgStatus` (M6 reliable delivery).
/// Layout: `msg_id(u16) state(u8)`. Correlates to an outbound message by its app-assigned msg_id.
class MsgStatus {
  final int msgId;
  final int state; // MsgState.delivered | MsgState.failed

  const MsgStatus({required this.msgId, required this.state});

  /// Parse a MsgStatus notification. Returns null on a runt frame.
  static MsgStatus? parse(Uint8List b) {
    if (b.length < 3) return null;
    return MsgStatus(msgId: b[0] | (b[1] << 8), state: b[2]);
  }
}

/// A decrypted inbound message pushed on `chrMsgStream`.
/// Layout: `src_id(u16) msg_id(u16) text_len(u8) text[text_len]`.
class InboundMsg {
  final int srcId; // sender node_id (reply address)
  final int msgId; // per-sender counter (dedup/ordering hint)
  final String text;

  const InboundMsg({required this.srcId, required this.msgId, required this.text});

  /// Parse a MsgStream notification. Returns null on a runt frame or a length that overruns.
  static InboundMsg? parse(Uint8List b) {
    if (b.length < 5) return null;
    final len = b[4];
    if (5 + len > b.length) return null;
    return InboundMsg(
      srcId: b[0] | (b[1] << 8),
      msgId: b[2] | (b[3] << 8),
      text: utf8.decode(b.sublist(5, 5 + len), allowMalformed: true),
    );
  }
}

/// Build the `chrAddFriend` payload `{node_id:u16, pubkey[32]}` (34 bytes). Pairs a peer BEE by
/// teaching this BEE the peer's node_id + public key (typically scanned from the peer's QR).
Uint8List buildAddFriend({required int nodeId, required List<int> pubkey}) {
  assert(pubkey.length == _pubkeyLen);
  final b = Uint8List(2 + _pubkeyLen);
  b[0] = nodeId & 0xFF;
  b[1] = (nodeId >> 8) & 0xFF;
  b.setRange(2, 2 + _pubkeyLen, pubkey);
  return b;
}

/// Build the `chrRemoveFriend` payload `{node_id:u16}` — tells the BEE to forget a peer's key
/// (unpair), reclaiming the NVS friend slot. Mirrors the firmware A_REMOVEFRIEND handler.
Uint8List buildRemoveFriend({required int nodeId}) =>
    Uint8List.fromList([nodeId & 0xFF, (nodeId >> 8) & 0xFF]);

/// Build the `chrSendMsg` payload `{dest_id:u16, msg_id:u16, text(utf8)}`. The app assigns [msgId]
/// so it can correlate the later delivery receipt (chrMsgStatus) back to the exact bubble. The BEE
/// seals + sends over the mesh and retries until ACKed; the plaintext never persists on the BEE.
/// Returns an empty list if the text is empty or exceeds [msgTextMax] UTF-8 bytes (the caller should
/// surface that rather than send a truncated message).
Uint8List buildSendMsg({required int destId, required int msgId, required String text}) {
  final t = utf8.encode(text);
  if (t.isEmpty || t.length > msgTextMax) return Uint8List(0);
  final b = BytesBuilder();
  b.addByte(destId & 0xFF);
  b.addByte((destId >> 8) & 0xFF);
  b.addByte(msgId & 0xFF);
  b.addByte((msgId >> 8) & 0xFF);
  b.add(t);
  return b.toBytes();
}
