# PROJECT BEE — Protocol Specification

*[`ARCHITECTURE.md`](ARCHITECTURE.md) is authoritative for the on-wire frame layout
(§4.1), encryption (§5), routing/dedup (§4.3), and BLE GATT services (§7). This document
details the **message-type body layouts** (0x01–0x04) that ride inside that frame; where
the two differ, ARCHITECTURE.md wins.*

## Overview

**Gossip protocol** for ESP-NOW mesh communication. BEEs share network intelligence, threat alerts, and vpet information with neighbors. For MVP, gossip is sealed under a single shared **swarm key** (AES-128-GCM), so any swarm member can read and verify it; per-recipient directed encryption is a v1.1 feature (see `0x04` below and ARCHITECTURE.md §5).

## Message Format

```
[Header] [Encrypted Payload]

Header (8 bytes):
  - Message ID (4 bytes) — unique per sender, for dedup
  - Sender ID (2 bytes) — BEE MAC suffix
  - Type (1 byte) — 0x01=scan, 0x02=threat, 0x03=vpet, 0x04=message
  - TTL (1 byte) — hops remaining

Encrypted Payload:
  - Timestamp (4 bytes)
  - Data (variable length, max ~230 bytes for ESP-NOW MTU)
```

## Message Types

### 0x01 — Scan Data
```
Type: Scan data (SSID, MAC, RSSI, channel)
Body:
  - SSID length (1 byte)
  - SSID (0-32 bytes)
  - MAC address (6 bytes)
  - RSSI (1 byte, signed)
  - Channel (1 byte)
  - Flags (1 byte) — encryption, hidden, etc.
```

### 0x02 — Threat Alert
```
Type: Security threat
Body:
  - Threat type (1 byte) — 0x01=deauth_flood, 0x02=rogue_ap, 0x03=csi_alert
  - Severity (1 byte) — 1-5
  - MAC/SSID (variable)
  - Timestamp (4 bytes)
```

### 0x03 — VPet Info (wired, carried as TLV_MOOD)
```
Type: VPet personality & mood
Body (TLV format) — each stat maps 1:1 to a real driver (ARCHITECTURE §6):
  - Mood (1 byte) — 0=dormant, 1=calm, 2=curious, 3=alert, 4=agitated, 5=fierce
  - Forage (1 byte) — ordinary discoveries (novel AP/STA/BLE/port), range 5–100
  - Alertness (1 byte) — danger: anomalies, rogue-AP, CSI motion, deauth, range 5–100
  - Bond (1 byte) — operator care (petting); anti-farmed, range 5–100
  - Resonance (1 byte) — swarm proximity + mood contagion, range 5–100
  - Stasis (1 byte) — 1 if encased in amber (dormant), 0 otherwise
```
The byte layout is unchanged from the pre-rework encoding (byte1..byte4); only the labels and
byte-3's driver (Courage→Bond) changed, so old and new BEEs stay wire-compatible. VPet moods
propagate across the swarm via gossip; receiving a peer's mood nudges the local BEE's arousal up
(never down) — "mood contagion" weighted by Resonance (ARCHITECTURE §6). Mood is honest: its
flavour follows the dominant recent driver, it is not `avg(stats)`.

### 0x04 — Directed Message (`MT_MSG`, MVP #8)
Directed 1:1 chat between paired BEEs. Firmware source of truth is
[`firmware/src/proto/msg.h`](../firmware/src/proto/msg.h). A message is **double-sealed**: an
inner AES-256-GCM layer under the pairwise DM key (`X25519(my_priv, peer_pub)` → HMAC-SHA256 KDF,
see [`proto/crypto`](../firmware/src/proto/crypto.h) `crypto_dm_*`) so **only the addressed
recipient can read it**, wrapped in the normal gossip AES-128-GCM swarm seal so every swarm member
relays it blind (dedup/TTL as usual). This is the inner, swarm-decrypted body carried in the
gossip frame:
```
Body (msg_type 0x04) — all fields little-endian:
  - dest_id (2 bytes) — recipient node_id (== gossip origin_id / STA-MAC low 16 bits)
  - src_id  (2 bytes) — sender node_id (reply address + selects the KDF peer key)
  - msg_id  (2 bytes) — per-sender counter (display/dedup + ACK correlation; NOT the gossip seq)
  - kind    (1 byte)  — 0x00 DATA (carries ciphertext) | 0x01 ACK (ct_len == 0)  [M6]
  - nonce   (12 bytes) — AES-256-GCM nonce for the inner seal
  - ct_len  (1 byte)  — inner ciphertext length (== plaintext length, ≤ 160; 0 for an ACK)
  - ct      (ct_len)  — inner AES-256-GCM ciphertext of the UTF-8 message
  - tag     (16 bytes) — inner AES-256-GCM auth tag
```
Plaintext is capped at **160 bytes** (`MSG_TEXT_MAX`) so a sealed frame (36 B fixed overhead + ct)
fits the 200-byte gossip payload budget. The inner seal's **AAD is the 7-byte cleartext addressing
header** `{dest_id, src_id, msg_id, kind}` (both ends reconstruct it identically), binding the
ciphertext to its addressing **and its kind** — so a DATA frame cannot be replayed or mutated into
an ACK (or vice-versa) without breaking the tag; the nonce is a fresh 96-bit random value per
message (a *retry* re-emits the byte-identical sealed frame — same nonce/plaintext — which is safe
under GCM). A valid inner tag authenticates the sender implicitly (both ends derive the same key).

**M6 reliable delivery.** An **ACK** is a `kind=0x01` frame with `ct_len == 0`, addressed back to
the original sender with the same `msg_id`; its tag authenticates the empty-payload frame under the
pairwise key, so only the addressed recipient can mint it. The sender retries a DATA frame on a
backoff until it receives the ACK (then the app shows *delivered*) or exhausts its retries (*failed*);
the receiver dedups on `(src_id, msg_id)` so a retried DATA re-ACKs but is never delivered twice.
If the recipient's phone is away, the receiver durably queues the message to SD (`/sdcard/msgq`) and
ACKs on acceptance, delivering when the phone reconnects. There is **no forward secrecy** (static
keys, deferred to v1.1). Pairing (learning a peer's `node_id`+pubkey) is out-of-band via QR — see
the Messaging BLE service below and ARCHITECTURE.md §5.4.

## Command Operations (phone → device over BLE)

Commands are written to the **Control Service's `Command` characteristic** (`BEE00101`).
Each command is a `{op(u16), a(i32), b(i32)}` triplet; some commands reinterpret the
struct for their specific needs. Firmware source of truth is
[`firmware/src/core/evt.h`](../firmware/src/core/evt.h) (`command_op_t` and specialized
structures like `deauth_cmd_t`).

| Op | Name | Struct | Notes |
|-----|------|--------|-------|
| `0x0010` | `CMD_VPET_INTERACT` | generic `command_evt_t` | user tapped/pet the bee |
| `0x0020` | `CMD_DEAUTH_FIRE` | `deauth_cmd_t` (below) | explicit deauth TX order (requires `CFG_DEAUTH_TEST_MODE`) |
| `0x0030` | `CMD_NETSCAN_START` | generic `command_evt_t`; `a` = scan profile (`0`=full, `-1`=ping/host-discovery, `-2`=ARP/L2 discovery, `>0`=single TCP port to sweep) | start STA connect + scan (requires `CFG_NETSCAN_ENABLED`) |
| `0x0031` | `CMD_NETSCAN_STOP` | generic `command_evt_t` | abort in-progress scan, disconnect, resume mesh |
| `0x0040` | `CMD_USBEE_RUN` | generic `command_evt_t` | run loaded DuckyScript payload (requires `CFG_USBEE_ARMED`) |
| `0x0041` | `CMD_USBEE_STOP` | generic `command_evt_t` | abort in-progress payload injection |

**deauth_cmd_t** (op=`0x0020`, 14 bytes total):
```c
typedef struct {
  uint16_t op;           // == 0x0020
  uint8_t  bssid[6];     // AP being spoofed (addr2/addr3 in frame)
  uint8_t  client[6];    // victim STA (addr1); FF:FF:FF:FF:FF:FF = broadcast
  uint8_t  channel;      // channel to burst on (0 = home channel)
  uint8_t  count;        // frames to send (clamped to 8; 0 = default burst)
} deauth_cmd_t;
```
Order-only: fires on this explicit, targeted command (the Queen app confirms first); there is no
arm flag. Every burst is audit-logged (target, count, TX result). Rate-limited (500 ms min between
orders), bounded (≤8 frames/order), never auto-targets. See ARCHITECTURE.md §2.4.

## TLV Record Vocabulary (shared serializer)

The gossip payload body **and** the BLE `ScanStream` carry the same records, so one
serializer feeds both transports (ARCHITECTURE.md §4.2/§7.2). Firmware source of truth is
[`firmware/src/proto/tlv.h`](../firmware/src/proto/tlv.h) — this table must match it
byte-for-byte. A record is `type(1) len(1) value(len)`, values **little-endian**:

| Type | Name | Value layout |
|------|------|--------------|
| `0x01` | `AP` | `mac[6] rssi(i8) ch(u8) flags(u8) ssid_len(u8) ssid[ssid_len]` |
| `0x02` | `STA` | `mac[6] rssi(i8) ch(u8)` |
| `0x03` | `BLE` | `mac[6] rssi(i8) appearance(u16)` |
| `0x04` | `PORT` | `mac[6] port(u16) proto(u8)` — host IPv4 in `mac[0..3]`. `port=0` (proto 0) = a ping/ARP "host alive" marker, not an open port. |
| `0x05` | `CSI` | `mac[6] doppler_cq(i16)` |
| `0x06` | `ANOM` | `mac[6] flags(u16) ch(u8) rssi(i8) subtype(u8) sources(u8)` — subtype: 0=deauth, 1=disassoc, 2=pwnagotchi, 3=pineapple(OUI hint), 4=multi-SSID/KARMA, 5=BLE Find-My/AirTag, 6=BLE Flipper Zero, 7=BLE card-skimmer, 8=BLE Flock camera. For floods (0/1) `flags`=intensity (frames/window) and `sources`=distinct spoofed transmitter MACs (1≈targeted, many≈carpet spoof). For the device sniffers (2–4) `mac`=the device/BSSID source and `sources`=0; multi-SSID puts its distinct-SSID count in `flags`, pwn/pineapple leave `flags`=0. Legacy 8-byte form (mac+flags only) still decodes; trailing 4 bytes optional. |
| `0x10` | `MOOD` | `mood(u8) forage(u8) alert(u8) bond(u8) reson(u8) stasis(u8)` |
| `0x11` | `STAT` | reserved (stats currently fold into `0x10`) |
| `0x20` | `ORIGIN` | `origin_id(u16)` — attribution marker (see below) |

**`0x20 ORIGIN` (attribution marker).** Emitted by `ble_bridge` into the ScanStream area when
the origin of the records being forwarded changes: records that follow belong to that origin
(a swarm peer's `origin_id`) until the next marker. Absence = origin `0` (this BEE) — local
records need no marker, and each chunk resets to `0` (it parses standalone). This surfaces the
provenance the mesh already tracks (gossip stamps `origin_id` on re-published peer records) so
the phone can attribute peer scans/moods in Swarm Intel. A decoder that ignores `0x20` still
parses the stream (forward-compatible); the marker is ble_bridge-only and harmless on the mesh.

`AP.flags` bits: `0x01` encrypted (Privacy capability), `0x02` hidden SSID. Records never
span chunk/frame boundaries — a serializer that can't fit the next record flushes first.

## Encryption

**Key exchange:** QR code pairing (user scans QR from phone app). Pre-shared session key for mesh.

**Algorithm:** AES-128-**GCM** — authenticated encryption, hardware-accelerated AES on
the ESP32-S3. GCM is used over plain CTR so mesh frames are **tamper-evident**: an
attacker in RF range cannot inject or bit-flip gossip without the auth tag failing.
Overhead is a 12-byte nonce (per-origin salt + counter, never reused under a key) plus a
16-byte auth tag (~28 B), which fits inside the 250-byte ESP-NOW MTU.

See [`ARCHITECTURE.md`](ARCHITECTURE.md) §5 for key exchange (X25519 QR pairing → swarm
key) and §4.1 for the authoritative frame layout, which **supersedes** the 8-byte header
sketched above (it adds magic/version/hop-count and the nonce+tag framing).

## Routing

1. **Local broadcast:** BEE sends to all neighbors (ESP-NOW range ~100m)
2. **Relay:** If TTL > 0, neighbors decrement TTL and rebroadcast
3. **Deduplication:** LRU seen-cache keyed on `(origin_id, seq)`; a seen record is dropped and not relayed (ARCHITECTURE.md §4.3)
4. **Novelty:** Only relay if payload is new to this BEE

## Phone Integration (BLE)

GATT services are defined authoritatively in ARCHITECTURE.md §7; the **concrete UUID
values** below match [`firmware/src/mod/ble_bridge/ble_uuids.h`](../firmware/src/mod/ble_bridge/ble_uuids.h)
and the Flutter Queen must use them verbatim. Base 128-bit UUID is
`BEE0xxxx-B33F-4BEE-8EE0-000000000000`; Battery Level uses the SIG 16-bit `0x2A19`.

| Service | UUID | Characteristic | UUID | Op | Body |
|---------|------|----------------|------|----|------|
| Control | `BEE00001` | Command | `BEE00101` | write | `{op(u16), a(i32), b(i32)}` |
| | | Config | `BEE00102` | r/w | `{key(u16), value(i32)}` |
| | | Status | `BEE00103` | notify | `{mode(u8), channel(u8), caps(u8)}` — `caps` bit0=deauth present, bit1=Ducky-(hid)-mode-live i.e. a USBEE RUN will really type (read-only; byte optional on old fw) |
| | | NetscanTarget | `BEE00104` | write | `{ssid_len(u8), ssid, pass_len(u8), pass}` (empty = clear) |
| | | NetscanStatus | `BEE00105` | notify | `{state(u8), reason(u8), hosts(u16), ports(u16), ip[4], ssid_len(u8), ssid}` |
| Scan Data | `BEE00002` | ScanStream | `BEE00201` | notify | chunk frame (below) |
| | | ScanControl | `BEE00202` | write | pagination/backpressure |
| Telemetry | `BEE00003` | Battery | `0x2A19` | notify | SIG Battery Level |
| | | Metrics | `BEE00302` | notify | uptime/heap/drops |
| VPet | `BEE00004` | Stats | `BEE00401` | notify/read | `{mood(u8), forage(u8), alert(u8), bond(u8), reson(u8), stasis(u8)}` (this BEE / origin 0) |
| | | Interact | `BEE00402` | write | any write = interaction event (pet bump) |
| Messaging | `BEE00005` | Identity | `BEE00501` | read | `{node_id(u16), pubkey[32]}` — this BEE's X25519 identity, rendered as a QR for pairing |
| | | AddFriend | `BEE00502` | write | `{node_id(u16), pubkey[32]}` — teach this BEE a peer (scanned from the peer's QR) |
| | | RemoveFriend | `BEE00506` | write | `{node_id(u16)}` — forget a peer (unpair): drops the key from NVS, reclaiming the 32-slot friend table |
| | | SendMsg | `BEE00503` | write | `{dest_id(u16), msg_id(u16), text(utf8, ≤160)}` — app assigns msg_id; BEE seals, sends, retries til ACK; plaintext never persists |
| | | MsgStream | `BEE00504` | notify | `{src_id(u16), msg_id(u16), len(u8), text}` — inbound, already decrypted by the BEE |
| | | MsgStatus | `BEE00505` | notify | `{msg_id(u16), state(u8)}` — delivery receipt for an outbound msg: `0x00` delivered, `0x01` failed (M6) |

**ScanStream chunk frame** (§7.2), MTU target 247:
```
 byte 0    flags        FIRST 0x01 | LAST 0x02 | MORE 0x04
 byte 1    chunk_seq    wraps at 256
 byte 2-3  total_chunks 0xFFFF = streaming/unknown (current impl)
 byte 4-5  payload_crc16  CCITT (poly 0x1021, init 0xFFFF), over payload only
 byte 6..  TLV records  (vocabulary above)
```

- *(PCAP is written to the SD card at `/pcaps/beeNNNN.pcap`, not sent over BLE. Directed messaging rides the Messaging service + the mesh `MT_MSG` frame above — writes are `WRITE_ENC`; the BEE owns the X25519 key and does the sealing/opening, so the phone never handles ciphertext.)*

**NetscanTarget** (`BEE00104`, write) lets the operator pick the network `netscan` joins,
instead of it auto-resolving the strongest OPEN AP. The phone writes
`{ssid_len(u8), ssid[1..32], pass_len(u8), pass[0..63]}` (an empty write clears it);
`ble_bridge` drops it into the **RAM-only** target store (`core/netscan_target`, never
persisted to flash) which `netscan` reads at scan start, taking precedence over the
auto/OPEN-only path. Security: the characteristic is `WRITE_ENC`, so the passphrase rides
an **encrypted** link — `ble_bridge` runs LE Secure Connections with bonding, and the whole
control-write surface (Command/Config/NetscanTarget/ScanControl/VPetInteract) requires an
encrypted link, so a passive sniffer can't read creds or inject control. The Xiao is
screenless (IO = NoInputNoOutput) so pairing is **Just Works** — encrypted but not
MITM-authenticated at first pairing; QR/OOB pairing is the tracked hardening. Notifications
(ScanStream/Status/telemetry) stay open so any phone can watch the swarm. Not a weapon gate
(netscan itself is still gated by `CFG_NETSCAN_ENABLED`).

**NetscanStatus** (`BEE00105`, notify) makes a netscan run observable to the phone — the
raw `OBS_PORT` records alone can't tell "joined the AP but found nothing" from "never
joined". `netscan` publishes a `netscan_status_t` on `TOPIC_STATUS` at each transition and
`ble_bridge` forwards it as
`{state(u8), reason(u8), hosts(u16 LE), ports(u16 LE), ip[4], ssid_len(u8), ssid}`.
`state` ∈ {0 idle, 1 connecting, 2 scanning, 3 done, 4 failed}; `reason` ∈ {0 none,
1 no_target, 2 no_lease, 3 no_sta, 4 join, 5 aborted, 6 disabled} (meaningful on
done/failed). `ip` is the leased IPv4 (`0.0.0.0` before DHCP), and `hosts`/`ports` are the
running per-run totals. `ble_bridge` is the sole `TOPIC_STATUS` consumer today.

## Configuration Keys (Config Characteristic, `BEE00102`)

The phone writes a config key-value pair; the BEE persists it in NVS and publishes 
`EVT_CONFIG` so modules react immediately. Authoritative enum in 
[`firmware/src/core/config.h`](../firmware/src/core/config.h):

| Key | Name | Values | Notes |
|-----|------|--------|-------|
| 1 | `CFG_HOME_CHANNEL` | 1, 6, or 11 | ESP-NOW mesh rendezvous channel; default 6 |
| 2 | `CFG_POWER_MODE` | 0=ACTIVE, 1=PATROL, 2=DORMANT | Radio/VPet power state |
| 3 | `CFG_SCAN_INTENSITY` | 0–3 | WiFi/BLE scan dwell and rate |
| 4 | `CFG_DEAUTH_TEST_MODE` | 0=off, 1=armed | **Vestigial** — deauth is now order-only (fires on `CMD_DEAUTH_FIRE`); kept for wire-key stability. Still refused over BLE. |
| 5 | `CFG_USB_MODE` | 0=cdc, 1=hid | USB role selector (cdc = CDC-ACM serial console; hid = USBEE HID keyboard). **BLE-settable** — a write reboots the BEE to re-enumerate. |
| 6 | `CFG_MAX_RELAY_DEPTH` | 1–10 | Gossip relay hop limit (default 3) |
| 7 | `CFG_VPET_STATS` | packed u32 | Persistence: `forage \| (alert<<8) \| (bond<<16) \| (reson<<24)` (internal; byte order unchanged from the pre-rework packing) |
| 8 | `CFG_CSI_ENABLED` | 0=off, 1=on | WiFi motion tripwire armed/disarmed (default off, opt-in) |
| 9 | `CFG_PCAP_ENABLED` | 0=off, 1=on | PCAP-to-SD capture arm/disarm (exclusive WiFi consumer, writes `/pcaps/*.pcap`, default off) |
| 10 | `CFG_PCAP_CHANNEL` | 0–13 | Channel PCAP dwells on while armed (0 = home channel) |
| 11 | `CFG_NETSCAN_ENABLED` | 0=off, 1=on | STA connect + port scan enable/disable (default off, opt-in) |
| 12 | `CFG_NETSCAN_OPEN_ONLY` | 0=allow all, 1=only OPEN | Auto-connect target filter (default 1; safety rail) |
| 13 | `CFG_USBEE_ARMED` | 0=off, 1=armed | **Vestigial** — USBEE is now order-only (fires on `CMD_USBEE_RUN`; really types only when `CFG_USB_MODE`=hid); kept for wire-key stability. Still refused over BLE. |
| 14 | `CFG_BEACON_MS` | ms (0=Dark) | Stealth Mode beacon cadence: Lively 5000 / Normal 15000 / Stealth 60000 / Dark 0 (mesh-silent). **Not gated** — benign, BLE-settable |

**Refused keys** (`CFG_DEAUTH_TEST_MODE`, `CFG_USBEE_ARMED`) are rejected over BLE by
`ble_bridge`'s `cfg_key_is_gated()`. These are now **vestigial** — nothing reads them — but they
stay off the BLE path as a courtesy. **`CFG_USB_MODE` is BLE-settable** (it's a modal port
selector, not a weapon); a write persists it and reboots the BEE to re-enumerate USB. Every other
key, including `CFG_BEACON_MS`, is BLE-settable.

**Operator-armed offensive model.** There is no arm flag and no physical arm vector — `mod/armgate`
was retired. `deauth`/`usbee` fire on explicit orders (`CMD_DEAUTH_FIRE` / `CMD_USBEE_RUN`); the
Queen app **warns + confirms** before sending each (suppressible via a phone-local "skip fire
confirmations" toggle). Honest rails stay in firmware: deauth is bounded/rate-limited/audited and
never auto-targets; USBEE really types only when `CFG_USB_MODE`=hid, else it's an audited dry-run.
The Status characteristic **byte 2** now carries capability/mode flags (bit0 deauth present, bit1
Ducky-mode-live), read-only, so the STINGER tab shows what a RUN will actually do.

## Backpressure & Flow Control

If BEE is overwhelmed:
1. Pause mesh relay (keep receiving, drop forwarding)
2. Local buffering (up to N messages in LittleFS)
3. Resume when queue drops below threshold

## Ordering (supersedes clock synchronization)

There is **no global clock**. Ordering and deduplication use a per-origin monotonic
`seq` counter, not wall-clock time (ARCHITECTURE.md §4.3). Phone-set time is
**display-only** — it labels events for the user and never drives protocol decisions.

## Future Extensions

- **Raid boss protocol:** Swarm coordinates damage packets to shared boss endpoint
- **Multipath routing:** For dense swarms, route via multiple paths
- **Compression:** Dictionary-based payload compression for bandwidth savings

---

See [`ARCHITECTURE.md`](ARCHITECTURE.md) for system design.
