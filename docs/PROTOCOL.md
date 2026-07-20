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
Body (TLV format):
  - Mood (1 byte) — 0=dormant, 1=calm, 2=curious, 3=alert, 4=agitated, 5=fierce
  - Alertness (1 byte) — scan responsiveness, range 5–100
  - Threat Sense (1 byte) — anomaly sensitivity, range 5–100
  - Courage (1 byte) — aggressiveness, range 5–100
  - Resonance (1 byte) — swarm influence, range 5–100
  - Stasis (1 byte) — 1 if encased in amber (dormant), 0 otherwise
```
VPet moods propagate across the swarm via gossip; receiving a peer's mood nudges 
the local BEE's arousal up (never down) — "mood contagion" weighted by Resonance (ARCHITECTURE §6).

### 0x04 — Encrypted Message (v1.1 — not in MVP)
*Directed chat needs pairwise X25519 sessions (ARCHITECTURE.md §5.3); MVP messaging is swarm-broadcast only. Reserved body layout:*
```
Type: Person-to-person chat
Body:
  - Recipient ID (2 bytes) — target BEE MAC suffix
  - Sender ID (2 bytes) — for replies
  - Message (variable, max ~200 bytes)
```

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
| `0x0030` | `CMD_NETSCAN_START` | generic `command_evt_t` | start STA connect + port scan (requires `CFG_NETSCAN_ENABLED`) |
| `0x0031` | `CMD_NETSCAN_STOP` | generic `command_evt_t` | abort in-progress scan, disconnect, resume mesh |
| `0x0040` | `CMD_BADUSB_RUN` | generic `command_evt_t` | run loaded DuckyScript payload (requires `CFG_BADUSB_ARMED`) |
| `0x0041` | `CMD_BADUSB_STOP` | generic `command_evt_t` | abort in-progress payload injection |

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
Gated by `CFG_DEAUTH_TEST_MODE` (must be armed before each fire). Every burst is audit-logged
(target, count, TX result). Rate-limited (500 ms min between orders). See ARCHITECTURE.md §2.4.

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
| `0x04` | `PORT` | `mac[6] port(u16) proto(u8)` |
| `0x05` | `CSI` | `mac[6] doppler_cq(i16)` |
| `0x06` | `ANOM` | `mac[6] flags(u16)` |
| `0x10` | `MOOD` | `mood(u8) alert(u8) threat(u8) courage(u8) reson(u8) stasis(u8)` |
| `0x11` | `STAT` | reserved (stats currently fold into `0x10`) |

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
| | | Status | `BEE00103` | notify | `{mode(u8), channel(u8)}` |
| | | NetscanTarget | `BEE00104` | write | `{ssid_len(u8), ssid, pass_len(u8), pass}` (empty = clear) |
| | | NetscanStatus | `BEE00105` | notify | `{state(u8), reason(u8), hosts(u16), ports(u16), ip[4], ssid_len(u8), ssid}` |
| Scan Data | `BEE00002` | ScanStream | `BEE00201` | notify | chunk frame (below) |
| | | ScanControl | `BEE00202` | write | pagination/backpressure |
| Telemetry | `BEE00003` | Battery | `0x2A19` | notify | SIG Battery Level |
| | | Metrics | `BEE00302` | notify | uptime/heap/drops |
| VPet | `BEE00004` | Stats | `BEE00401` | notify/read | `{mood(u8), alert(u8), threat(u8), courage(u8), reson(u8), stasis(u8)}` |
| | | Interact | `BEE00402` | write | any write = interaction event (pet bump) |

**ScanStream chunk frame** (§7.2), MTU target 247:
```
 byte 0    flags        FIRST 0x01 | LAST 0x02 | MORE 0x04
 byte 1    chunk_seq    wraps at 256
 byte 2-3  total_chunks 0xFFFF = streaming/unknown (current impl)
 byte 4-5  payload_crc16  CCITT (poly 0x1021, init 0xFFFF), over payload only
 byte 6..  TLV records  (vocabulary above)
```

- *(PCAP streams over USB-C CDC, not BLE; directed messaging is v1.1)*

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
| 4 | `CFG_DEAUTH_TEST_MODE` | 0=off, 1=armed | Ethics gate for deauth TX (requires explicit arm each session) |
| 5 | `CFG_USB_MODE` | 0=cdc, 1=hid | USB role selection (CDC-ACM for PCAP/console, HID for BadUSB) |
| 6 | `CFG_MAX_RELAY_DEPTH` | 1–10 | Gossip relay hop limit (default 3) |
| 7 | `CFG_VPET_STATS` | packed u32 | Persistence: `alert \| (threat<<8) \| (courage<<16) \| (reson<<24)` (internal) |
| 8 | `CFG_CSI_ENABLED` | 0=off, 1=on | WiFi motion tripwire armed/disarmed (default off, opt-in) |
| 9 | `CFG_NETSCAN_ENABLED` | 0=off, 1=on | STA connect + port scan enable/disable (default off, opt-in) |
| 10 | `CFG_NETSCAN_OPEN_ONLY` | 0=allow all, 1=only OPEN | Auto-connect target filter (default 1; safety rail) |
| 11 | `CFG_BADUSB_ARMED` | 0=off, 1=armed | Ethics gate for BadUSB HID injection (requires explicit arm each session; local-only) |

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
