// Protocol conformance tests — the app-side "bench". These hand-assemble the exact bytes
// firmware/src/proto/tlv.cpp and ble_bridge.cpp emit and assert the Dart decoders read
// them back correctly (offsets, endianness, signedness, CRC). No hardware/BLE needed.
import 'dart:convert';
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:bee_queen/protocol/tlv.dart';
import 'package:bee_queen/protocol/chunk.dart';
import 'package:bee_queen/protocol/wire.dart';
import 'package:bee_queen/protocol/msg.dart';
import 'package:bee_queen/models/observation.dart';

void main() {
  group('CRC-16/CCITT-FALSE', () {
    test('matches the standard check value (proves parity with firmware crc16)', () {
      // The canonical CRC-16/CCITT-FALSE check: ASCII "123456789" => 0x29B1.
      final data = Uint8List.fromList('123456789'.codeUnits);
      expect(crc16Ccitt(data), 0x29B1);
    });
  });

  group('TLV decode (mirrors tlv.cpp)', () {
    test('TLV_AP: mac/rssi/channel/flags/ssid', () {
      // type=0x01 len=13 : mac[6] rssi(i8) ch flags ssid_len ssid("bee")
      final rec = Uint8List.fromList([
        0x01, 0x0D, //
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, // mac
        0xC4, // rssi = -60
        0x06, // channel 6
        0x02, // flags = OBSF_ENCRYPTED
        0x03, 0x62, 0x65, 0x65, // ssid_len=3 "bee"
      ]);
      final r = decodeTlv(rec, 0);
      expect(r.consumed, 15);
      final o = r.obs!;
      expect(o.kind, ObsKind.wifiAp);
      expect(o.macString, 'AA:BB:CC:DD:EE:FF');
      expect(o.rssi, -60);
      expect(o.channel, 6);
      expect(o.isEncrypted, true);
      expect(o.ssid, 'bee');
    });

    test('TLV_PORT: little-endian port + proto', () {
      final rec = Uint8List.fromList([
        0x04, 0x09, //
        0xC0, 0xA8, 0x01, 0x01, 0x00, 0x00, // host addr in mac field
        0x16, 0x00, // port 22 LE
        0x06, // proto tcp
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.kind, ObsKind.port);
      expect(o.port, 22);
      expect(o.proto, 6);
    });

    test('TLV_CSI: signed doppler', () {
      final rec = Uint8List.fromList([
        0x05, 0x08, //
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, //
        0x9C, 0xFF, // -100 LE (i16)
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.kind, ObsKind.csiEvent);
      expect(o.dopplerCq, -100);
    });

    test('TLV_ANOM extended: mac/intensity + ch/rssi/subtype/sources fingerprint', () {
      // type=0x06 len=12 : mac[6] flags(u16 LE) ch rssi(i8) subtype sources
      final rec = Uint8List.fromList([
        0x06, 0x0C, //
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // spoofed src (all-zero placeholder)
        0x0C, 0x00, // intensity = 12 in window
        0x0B, // channel 11
        0xD3, // rssi = -45
        0x01, // subtype = disassoc
        0x05, // 5 distinct sources
      ]);
      final r = decodeTlv(rec, 0);
      expect(r.consumed, 14);
      final o = r.obs!;
      expect(o.kind, ObsKind.anomaly);
      expect(o.anomIntensity, 12);
      expect(o.channel, 11);
      expect(o.rssi, -45);
      expect(o.anomKind, AnomSubtype.disassoc);
      expect(o.anomSources, 5);
      // all-zero src + multiple sources → carpet/broadcast classification.
      expect(o.anomClass, 'broadcast');
      expect(o.anomLabel, 'DISASSOC FLOOD · broadcast');
    });

    test('TLV_ANOM targeted: single real source → targeted classification', () {
      final rec = Uint8List.fromList([
        0x06, 0x0C, //
        0x38, 0xA0, 0x67, 0xA9, 0x82, 0x91, // a real BSSID
        0x08, 0x00, // intensity 8
        0x06, // channel 6
        0xC2, // rssi -62
        0x00, // subtype deauth
        0x01, // 1 distinct source
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.anomKind, AnomSubtype.deauth);
      expect(o.anomClass, 'targeted');
      expect(o.anomLabel, 'DEAUTH FLOOD · targeted');
    });

    test('TLV_ANOM legacy 8-byte form still decodes (no fingerprint)', () {
      // Old firmware: mac[6] flags(u16) only, len 8. Extra fields stay null/0.
      final rec = Uint8List.fromList([
        0x06, 0x08, //
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, //
        0x0A, 0x00, // intensity 10
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.kind, ObsKind.anomaly);
      expect(o.anomIntensity, 10);
      expect(o.anomSubtype, isNull);
      expect(o.anomSources, isNull);
      expect(o.anomKind, isNull);
      expect(o.anomClass, 'flood'); // no source data → generic
    });

    test('TLV_ANOM pwnagotchi sniffer: subtype 2, device MAC, cool tint', () {
      final rec = Uint8List.fromList([
        0x06, 0x0C, //
        0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD, // pwnagotchi fixed source MAC
        0x00, 0x00, // intensity 0 (not a flood)
        0x07, // channel 7
        0xCB, // rssi -53
        0x02, // subtype = pwnagotchi
        0x00, // sources 0
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.anomKind, AnomSubtype.pwnagotchi);
      expect(o.anomIsFlood, isFalse);
      expect(o.anomIsHot, isFalse); // informational, not a threat to us
      expect(o.anomHeadline, 'PWNAGOTCHI');
      expect(o.macString, 'DE:AD:BE:EF:DE:AD');
    });

    test('TLV_ANOM pineapple sniffer: subtype 3, OUI hint badge, hot', () {
      final rec = Uint8List.fromList([
        0x06, 0x0C, //
        0x00, 0x13, 0x37, 0x11, 0x22, 0x33, // Hak5 leet OUI source
        0x00, 0x00, //
        0x01, // channel 1
        0xC0, // rssi -64
        0x03, // subtype = pineapple
        0x00, //
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.anomKind, AnomSubtype.pineapple);
      expect(o.anomIsHot, isTrue);
      expect(o.anomBadge, 'oui hint');
      expect(o.anomLabel, 'PINEAPPLE? · oui hint');
    });

    test('TLV_ANOM multi-SSID/KARMA sniffer: subtype 4, SSID count in intensity', () {
      final rec = Uint8List.fromList([
        0x06, 0x0C, //
        0x38, 0xA0, 0x67, 0xA9, 0x82, 0x91, // the evil-twin BSSID
        0x08, 0x00, // intensity = 8 distinct SSIDs
        0x06, // channel 6
        0xBE, // rssi -66
        0x04, // subtype = multiSsid
        0x00, // sources unused
      ]);
      final o = decodeTlv(rec, 0).obs!;
      expect(o.anomKind, AnomSubtype.multiSsid);
      expect(o.anomIsFlood, isFalse);
      expect(o.anomIsHot, isTrue);
      expect(o.anomIntensity, 8);
      expect(o.anomBadge, '8 ssids');
      expect(o.anomLabel, 'MULTI-SSID / KARMA · 8 ssids');
    });

    test('TLV_ANOM BLE sniffers: subtypes 5-8 decode to the right label + tint', () {
      Observation bleAnom(int subtype) => decodeTlv(
            Uint8List.fromList([
              0x06, 0x0C, //
              0x11, 0x22, 0x33, 0x44, 0x55, 0x66, // BLE device MAC
              0x00, 0x00, // flags 0
              0x00, // channel 0 (BLE carries none)
              0xC0, // rssi -64
              subtype, //
              0x00, //
            ]),
            0,
          ).obs!;

      final airtag = bleAnom(5);
      expect(airtag.anomKind, AnomSubtype.bleAirtag);
      expect(airtag.anomIsBle, isTrue);
      expect(airtag.anomIsFlood, isFalse);
      expect(airtag.anomHeadline, 'FIND MY DEVICE'); // ambient, not a tracker threat
      expect(airtag.anomBadge, 'nearby');
      expect(airtag.anomIsHot, isFalse); // ambient, never a red alert

      expect(bleAnom(6).anomHeadline, 'FLIPPER ZERO');
      expect(bleAnom(6).anomBadge, 'ble gear');

      final skimmer = bleAnom(7);
      expect(skimmer.anomHeadline, 'SKIMMER MODULE?');
      expect(skimmer.anomIsHot, isTrue); // fraud device → hot

      expect(bleAnom(8).anomHeadline, 'FLOCK CAMERA');
      expect(bleAnom(8).anomIsHot, isTrue); // surveillance → hot
    });

    test('TLV_MOOD: mood + 4 stats (forage/alertness/bond/reson) + stasis', () {
      // byte order (tlv_encode_vpet): mood, forage, alertness, bond, resonance, stasis.
      final rec = Uint8List.fromList([
        0x10, 0x06, //
        0x03, 0x32, 0x28, 0x1E, 0x14, 0x00, // ALERT, forage50, alert40, bond30, reson20
      ]);
      final v = decodeTlv(rec, 0).vpet!;
      expect(v.mood, VpetMood.alert);
      expect(v.forage, 50);
      expect(v.alertness, 40);
      expect(v.bond, 30);
      expect(v.resonance, 20);
      expect(v.stasis, false);
      expect(v.originId, 0); // no marker → local
    });

    test('TLV_ORIGIN marker sets the current origin for the walker', () {
      // type=0x20 len=2 value=0xA524 (LE) → origin 0x24A5.
      final rec = Uint8List.fromList([0x20, 0x02, 0xA5, 0x24]);
      final r = decodeTlv(rec, 0);
      expect(r.consumed, 4);
      expect(r.originMarker, 0x24A5);
      expect(r.obs, isNull);
      expect(r.vpet, isNull);
    });

    test('decodeTlv stamps the passed origin onto produced records', () {
      final rec = Uint8List.fromList([
        0x02, 0x08, // TLV_STA
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0xC4, 0x06,
      ]);
      final o = decodeTlv(rec, 0, origin: 0x1234).obs!;
      expect(o.originId, 0x1234);
      expect(o.isPeer, true);
    });

    test('unknown type is consumed and skipped, not fatal', () {
      final rec = Uint8List.fromList([0x11, 0x02, 0xAA, 0xBB]); // TLV_STAT reserved
      final r = decodeTlv(rec, 0);
      expect(r.consumed, 4);
      expect(r.obs, isNull);
      expect(r.vpet, isNull);
    });

    test('truncated record stops the parse (consumed==0)', () {
      final rec = Uint8List.fromList([0x01, 0x0D, 0xAA]); // claims 13, has 1
      expect(decodeTlv(rec, 0).consumed, 0);
    });

    test('decodeTlvArea attributes records to origin markers (default 0 first)', () {
      // local STA (no marker → origin 0), then ORIGIN 0xBEEF, then a peer STA + peer MOOD.
      final area = Uint8List.fromList([
        0x02, 0x08, 0x0A, 0, 0, 0, 0, 0, 0xC4, 0x01, // local STA
        0x20, 0x02, 0xEF, 0xBE, //                     ORIGIN 0xBEEF
        0x02, 0x08, 0x0B, 0, 0, 0, 0, 0, 0xC0, 0x06, // peer STA
        0x10, 0x06, 0x02, 0x10, 0x20, 0x30, 0x40, 0x00, // peer MOOD (CURIOUS)
      ]);
      final batch = decodeTlvArea(area);
      expect(batch.observations.length, 2);
      expect(batch.observations[0].originId, 0); // before any marker
      expect(batch.observations[1].originId, 0xBEEF); // after marker
      expect(batch.vpets.length, 1);
      expect(batch.vpets.first.originId, 0xBEEF);
      expect(batch.vpets.first.isPeer, true);
    });

    test('TLV_SHADOW decodes a persistence hit', () {
      // type,len, mac[6], rssi, tier, windows, locations, score, first_ms(LE u32)
      final buf = Uint8List.fromList([
        0x07, 15,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
        0xD7,        // rssi -41
        2,           // tier = tracker
        4,           // windows
        2,           // locations
        200,         // score
        0x40, 0xE2, 0x01, 0x00, // first_ms = 123456
      ]);
      final r = decodeTlv(buf, 0);
      expect(r.consumed, 17);
      final o = r.obs!;
      expect(o.kind, ObsKind.shadow);
      expect(o.rssi, -41);
      expect(o.tier, PersistTier.tracker);
      expect(o.shadowWindows, 4);
      expect(o.shadowLocations, 2);
      expect(o.shadowScore, 200);
      expect(o.shadowFirstMs, 123456);
    });

    test('TLV_SHADOW that is short-but-framed is skipped, not fatal', () {
      final buf = Uint8List.fromList([0x07, 4, 1, 2, 3, 4]);
      final r = decodeTlv(buf, 0);
      expect(r.consumed, 6);
      expect(r.obs, isNull);
    });

    test('TLV_AP decodes trailing age_s + active', () {
      // mac(6) rssi ch flags ssid_len 'wifi'(4) age=120(LE) active=0
      final v = <int>[1, 2, 3, 4, 5, 6, (-40) & 0xFF, 6, 0x02, 4, 119,105,102,105, 120,0, 0];
      final buf = Uint8List.fromList([0x01, v.length, ...v]);
      final r = decodeTlv(buf, 0);
      expect(r.obs!.ssid, 'wifi');
      expect(r.obs!.ageSeconds, 120);
      expect(r.obs!.active, false);
    });

    test('TLV_AP without trailing bytes defaults active/age', () {
      final v = <int>[1,2,3,4,5,6, (-40)&0xFF, 6, 0x02, 4, 119,105,102,105];
      final buf = Uint8List.fromList([0x01, v.length, ...v]);
      final r = decodeTlv(buf, 0);
      expect(r.obs!.ageSeconds, 0);
      expect(r.obs!.active, true);
    });

    test('TLV_BLE decodes name + age + active', () {
      // mac(6) rssi appearance(2) name_len 'HC-05'(5) age=0 active=1
      final v = <int>[10,11,12,13,14,15, (-55)&0xFF, 0x41,0x02, 5, 72,67,45,48,53, 0,0, 1];
      final buf = Uint8List.fromList([0x03, v.length, ...v]);
      final r = decodeTlv(buf, 0);
      expect(r.obs!.name, 'HC-05');
      expect(r.obs!.active, true);
    });

    test('an unknown tier byte degrades to randomized, never headlines', () {
      // A corrupt/future tier (9) must not clamp up into `tracker` and manufacture an alarm.
      final buf = Uint8List.fromList([
        0x07, 15,
        1, 2, 3, 4, 5, 6,
        0xD7, // rssi -41
        9, // tier — out of range
        4, 2, 200,
        0x40, 0xE2, 0x01, 0x00,
      ]);
      final o = decodeTlv(buf, 0).obs!;
      expect(o.tier, PersistTier.randomized);
      expect(o.shadowIsHeadline, isFalse);
    });
  });

  group('Chunk framing (mirrors ble_bridge flush_chunk)', () {
    test('parses a multi-record streaming chunk with valid CRC', () {
      final area = <int>[
        // TLV_AP "hi"
        0x01, 0x0C, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0xD0, 0x0B, 0x00,
        0x02, 0x68, 0x69,
        // TLV_MOOD
        0x10, 0x06, 0x01, 0x0A, 0x0B, 0x0C, 0x0D, 0x00,
      ];
      final areaBytes = Uint8List.fromList(area);
      final crc = crc16Ccitt(areaBytes);
      final frame = Uint8List.fromList([
        chunkFlagMore, 0x07, // flags=MORE, seq=7
        0xFF, 0xFF, // total = streaming
        crc & 0xFF, crc >> 8,
        ...area,
      ]);
      final res = parseChunk(frame)!;
      expect(res.crcOk, true);
      expect(res.isStreaming, true);
      expect(res.seq, 7);
      expect(res.batch.observations.length, 1);
      expect(res.batch.observations.first.ssid, 'hi');
      expect(res.batch.vpets.length, 1);
      expect(res.batch.vpets.first.mood, VpetMood.calm);
    });

    test('CRC mismatch yields empty batch, crcOk=false', () {
      final frame = Uint8List.fromList([
        0x04, 0x00, 0xFF, 0xFF, 0x00, 0x00, // bogus crc
        0x01, 0x0C, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0xD0, 0x0B, 0x00,
        0x02, 0x68, 0x69,
      ]);
      final res = parseChunk(frame)!;
      expect(res.crcOk, false);
      expect(res.batch.observations, isEmpty);
    });
  });

  group('Command/config builders (mirrors ble_bridge CmdCb/CfgCb)', () {
    test('simple command op is little-endian u16', () {
      final b = buildCommand(BeeCommand.netscanStart);
      expect(b, [0x30, 0x00]); // 0x0030 LE
    });

    test('netscan preset rides the START command a operand (i32 LE)', () {
      // Full scan → a = 0.
      expect(buildCommand(BeeCommand.netscanStart, a: ScanPreset.full.arg),
          [0x30, 0x00, 0x00, 0x00, 0x00, 0x00]);
      // HTTP → a = 80 (0x50).
      expect(ScanPreset.http.arg, 80);
      expect(buildCommand(BeeCommand.netscanStart, a: ScanPreset.http.arg),
          [0x30, 0x00, 0x50, 0x00, 0x00, 0x00]);
      // Ping → a = -1 (two's-complement i32, all 0xFF).
      expect(ScanPreset.ping.arg, -1);
      expect(buildCommand(BeeCommand.netscanStart, a: ScanPreset.ping.arg),
          [0x30, 0x00, 0xFF, 0xFF, 0xFF, 0xFF]);
      // ARP → a = -2.
      expect(ScanPreset.arp.arg, -2);
      expect(buildCommand(BeeCommand.netscanStart, a: ScanPreset.arp.arg),
          [0x30, 0x00, 0xFE, 0xFF, 0xFF, 0xFF]);
    });

    test('config write is {key:u16, value:i32} LE, 6 bytes', () {
      final b = buildConfig(BeeConfigKey.homeChannel, 11);
      expect(b, [0x01, 0x00, 0x0B, 0x00, 0x00, 0x00]);
    });

    test('no config key is gated over BLE (offensive keys removed)', () {
      expect(BeeConfigKey.homeChannel.isGatedOverBle, false);
      expect(BeeConfigKey.beaconMs.isGatedOverBle, false);
    });

    test('config keys keep their stable wire ids after the offensive-key removal', () {
      // Ids 4 (deauth test-mode), 5 (USB mode) and 13 (USBEE arm) were retired; survivors keep
      // their original ids so persisted NVS values and older firmware stay aligned.
      expect(BeeConfigKey.scanIntensity.key, 3);
      expect(BeeConfigKey.maxRelayDepth.key, 6);
      expect(BeeConfigKey.netscanOpenOnly.key, 12);
      expect(BeeConfigKey.beaconMs.key, 14);
    });
  });

  group('Netscan target frame (mirrors ble_bridge NetTgtCb)', () {
    test('secured: {ssid_len, ssid, pass_len, pass}', () {
      final b = buildNetscanTarget('bee', 'hunter2!');
      expect(b, [
        0x03, 0x62, 0x65, 0x65, // ssid_len=3 "bee"
        0x08, 0x68, 0x75, 0x6E, 0x74, 0x65, 0x72, 0x32, 0x21, // pass_len=8 "hunter2!"
      ]);
    });

    test('open network: pass_len 0, no pass bytes', () {
      final b = buildNetscanTarget('cafe', '');
      expect(b, [0x04, 0x63, 0x61, 0x66, 0x65, 0x00]); // "cafe" + pass_len 0
    });

    test('SSID is trimmed before framing', () {
      final b = buildNetscanTarget('  bee  ', '');
      expect(b, [0x03, 0x62, 0x65, 0x65, 0x00]);
    });

    test('empty/oversize inputs yield an empty frame (firmware clears the target)', () {
      expect(buildNetscanTarget('', 'x'), isEmpty); // no SSID
      expect(buildNetscanTarget('a' * 33, ''), isEmpty); // SSID > 32
      expect(buildNetscanTarget('ap', 'p' * 64), isEmpty); // pass > 63
    });
  });

  group('Netscan status frame (mirrors ble_bridge notify_netscan_status)', () {
    test('scanning: state/reason/hosts/ports LE + ip + ssid', () {
      // {state=2 scanning, reason=0, hosts=3 LE, ports=5 LE, ip=192.168.1.50, len=3 "bee"}
      final f = Uint8List.fromList([
        0x02, 0x00, //
        0x03, 0x00, // hosts 3
        0x05, 0x00, // ports 5
        192, 168, 1, 50, // ip
        0x03, 0x62, 0x65, 0x65, // "bee"
      ]);
      final s = parseNetscanStatus(f)!;
      expect(s.state, NetscanState.scanning);
      expect(s.reason, NetscanReason.none);
      expect(s.hosts, 3);
      expect(s.ports, 5);
      expect(s.ip, '192.168.1.50');
      expect(s.ssid, 'bee');
      expect(s.inProgress, true);
      expect(s.hasIp, true);
    });

    test('done: multi-byte counts decode little-endian', () {
      final f = Uint8List.fromList([
        0x03, 0x00, //
        0x02, 0x00, // hosts 2
        0x2C, 0x01, // ports 300 LE
        10, 0, 0, 5, //
        0x02, 0x68, 0x69, // "hi"
      ]);
      final s = parseNetscanStatus(f)!;
      expect(s.state, NetscanState.done);
      expect(s.ports, 300);
      expect(s.hosts, 2);
      expect(s.ssid, 'hi');
    });

    test('failed with empty ssid (no-target / disabled): len 0, ip zeroed', () {
      final f = Uint8List.fromList([0x04, 0x06, 0, 0, 0, 0, 0, 0, 0, 0, 0x00]);
      final s = parseNetscanStatus(f)!;
      expect(s.state, NetscanState.failed);
      expect(s.reason, NetscanReason.disabled);
      expect(s.ssid, '');
      expect(s.hasIp, false); // 0.0.0.0
    });

    test('runt frame (<11 bytes) parses to null', () {
      expect(parseNetscanStatus(Uint8List.fromList([0x02, 0x00, 0x03])), isNull);
    });
  });

  group('Messaging chars (mirrors ble_bridge Messaging service, §5.4 / proto/msg.h)', () {
    final pubkey = Uint8List.fromList(List.generate(32, (i) => i)); // 0x00..0x1F

    test('Identity read: {node_id:u16 LE, pubkey[32]}', () {
      final frame = Uint8List.fromList([0xA5, 0x24, ...pubkey]); // node 0x24A5 LE
      final id = BeeIdentity.parse(frame)!;
      expect(id.nodeId, 0x24A5);
      expect(id.pubkey, pubkey);
    });

    test('Identity runt frame (<34 bytes) parses to null', () {
      expect(BeeIdentity.parse(Uint8List.fromList([0xA5, 0x24, ...pubkey.sublist(0, 10)])), isNull);
    });

    test('AddFriend build: {node_id:u16 LE, pubkey[32]} == Identity.toWire round-trip', () {
      final b = buildAddFriend(nodeId: 0x24A5, pubkey: pubkey);
      expect(b.length, 34);
      expect(b.sublist(0, 2), [0xA5, 0x24]); // 0x24A5 LE
      expect(b.sublist(2), pubkey);
      // an identity read back out of these same bytes re-emits them verbatim (pairing loop).
      expect(BeeIdentity.parse(b)!.toWire(), b);
    });

    test('RemoveFriend build: {node_id:u16 LE}', () {
      expect(buildRemoveFriend(nodeId: 0x24A5), [0xA5, 0x24]);
    });

    test('SendMsg build: {dest_id:u16 LE, msg_id:u16 LE, utf8 text}', () {
      final b = buildSendMsg(destId: 0xBEEF, msgId: 0x0102, text: 'hi');
      expect(b, [0xEF, 0xBE, 0x02, 0x01, 0x68, 0x69]); // dest LE + msg_id LE + "hi"
    });

    test('SendMsg rejects empty and over-cap text (empty frame → nothing sent)', () {
      expect(buildSendMsg(destId: 1, msgId: 1, text: ''), isEmpty);
      expect(buildSendMsg(destId: 1, msgId: 1, text: 'a' * (msgTextMax + 1)), isEmpty);
      expect(buildSendMsg(destId: 1, msgId: 1, text: 'a' * msgTextMax).length, 4 + msgTextMax);
    });

    test('MsgStatus receipt: {msg_id:u16 LE, state:u8}', () {
      final d = MsgStatus.parse(Uint8List.fromList([0x02, 0x01, MsgState.delivered]))!;
      expect(d.msgId, 0x0102);
      expect(d.state, MsgState.delivered);
      final f = MsgStatus.parse(Uint8List.fromList([0xFF, 0x00, MsgState.failed]))!;
      expect(f.msgId, 0x00FF);
      expect(f.state, MsgState.failed);
      expect(MsgStatus.parse(Uint8List.fromList([0x01, 0x02])), isNull); // runt
    });

    test('MsgStream inbound: {src_id:u16, msg_id:u16, len:u8, text}', () {
      final frame = Uint8List.fromList([
        0x34, 0x12, // src 0x1234 LE
        0x07, 0x00, // msg_id 7
        0x03, 0x62, 0x65, 0x65, // len 3 "bee"
      ]);
      final m = InboundMsg.parse(frame)!;
      expect(m.srcId, 0x1234);
      expect(m.msgId, 7);
      expect(m.text, 'bee');
    });

    test('MsgStream rejects a length that overruns the frame', () {
      final frame = Uint8List.fromList([0x34, 0x12, 0x07, 0x00, 0x09, 0x62]); // claims 9, has 1
      expect(InboundMsg.parse(frame), isNull);
    });

    test('QR pairing round-trips {node_id, pubkey} and carries the AddFriend bytes', () {
      final id = BeeIdentity(nodeId: 0x24A5, pubkey: pubkey);
      final qr = id.qrEncode();
      expect(qr.startsWith('BEE1:'), isTrue);
      expect(qr.contains('='), isFalse); // padding stripped
      final back = BeeIdentity.qrDecode(qr)!;
      expect(back.nodeId, 0x24A5);
      expect(back.pubkey, pubkey);
      // the decoded identity teaches a peer the exact same bytes an AddFriend write carries.
      expect(back.toWire(), buildAddFriend(nodeId: 0x24A5, pubkey: pubkey));
    });

    test('QR decode rejects a wrong prefix, bad base64, and a wrong-length payload', () {
      expect(BeeIdentity.qrDecode('http://evil'), isNull);           // not a BEE code
      expect(BeeIdentity.qrDecode('BEE1:!!!!'), isNull);             // undecodable
      expect(BeeIdentity.qrDecode('BEE1:${base64Url.encode([1, 2, 3])}'), isNull); // 3 bytes != 34
    });
  });
}

// Local alias so the test reads cleanly without importing gatt.dart's ChunkFlag class.
const int chunkFlagMore = 0x04;
