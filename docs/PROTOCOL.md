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

### 0x03 — VPet Info
```
Type: VPet personality & mood
Body:
  - Alertness (1 byte, 0-255)
  - Threat Sense (1 byte)
  - Courage (1 byte)
  - Resonance (1 byte)
  - Mood (1 byte) — 0=dormant, 1=sad, 2=neutral, 3=happy, 4=excited
  - Activity (1 byte) — last scan time offset (minutes)
```

### 0x04 — Encrypted Message (v1.1 — not in MVP)
*Directed chat needs pairwise X25519 sessions (ARCHITECTURE.md §5.3); MVP messaging is swarm-broadcast only. Reserved body layout:*
```
Type: Person-to-person chat
Body:
  - Recipient ID (2 bytes) — target BEE MAC suffix
  - Sender ID (2 bytes) — for replies
  - Message (variable, max ~200 bytes)
```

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

GATT services are defined authoritatively in ARCHITECTURE.md §7. Summary:
- **Control** — commands: scan start/stop, power mode, channel, USB mode, arm deauth/BadUSB, trigger pairing
- **Scan Data** — chunked/paginated scan records
- **Telemetry** — battery level, metrics (uptime, peer count, drop counters)
- **VPet** — stats, mood, user interaction
- *(PCAP streams over USB-C CDC, not BLE; directed messaging is v1.1)*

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
