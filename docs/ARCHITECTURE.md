# PROJECT BEE — System Architecture

## High-Level View

```
┌─────────────────────────────────────────────────────────────┐
│ Mobile App (BLE Queen Bee)                                   │
│  - Network visualization                                      │
│  - Swarm aggregation                                          │
│  - VPet display                                               │
│  - Control panel                                              │
└──────────────────┬──────────────────────────────────────────┘
                   │ BLE (GATT Services)
                   │
        ┌──────────┴──────────────────┐
        │                             │
    ┌───▼────┐  ESP-NOW Mesh  ┌──────▼──┐
    │ BEE #1 │◄──────────────►│ BEE #2  │
    └────────┘                └─────────┘
        │                         │
        │     Optional LoRa       │
        └────────────────────────┘
```

## Component Architecture

### Firmware (ESP32 S3)

**Core modules:**

1. **WiFi Scanner** (`wifi_scanner/`)
   - Passive scanning (SSID, MAC, RSSI, channel)
   - Optional active mode (connect to open networks)
   - Deauth frame injection (proof-of-concept)
   - Handles channel hopping, packet sniffing

2. **BLE Scanner** (`ble_scanner/`)
   - Passive BLE device discovery
   - Advertisement sniffing
   - Device fingerprinting (MAC, service UUIDs)

3. **Network Scanner** (`network_scanner/`)
   - Connect to discovered networks (open or pre-configured)
   - nmap-like port enumeration
   - Service detection
   - Alive host discovery

4. **PCAP Streaming** (`pcap/`)
   - Capture WiFi/BLE frames
   - Real-time USB-C streaming to phone
   - Doesn't buffer locally (8MB flash constraint)

5. **CSI Motion Detection** (`csi/`)
   - Passive WiFi CSI analysis from nearby APs
   - Tripwire detection (movement in monitored space)
   - Real-time alerts to mesh
   - Toggleable feature

6. **ESP-NOW Mesh** (`mesh/`)
   - Neighbor discovery
   - Gossip protocol (novelty-only relay)
   - Message routing with TTL
   - Deduplication

7. **Encryption** (`encryption/`)
   - AES-128-CTR for mesh payloads
   - Key exchange via QR code pairing
   - Per-session key management

8. **VPet System** (`vpet/`)
   - Personality stats (Alertness, Threat Sense, Courage, Resonance)
   - Mood calculation (based on activity, threat level, swarm proximity)
   - Stasis/amber mechanics (no permadeath)
   - Experience gains from network activities

9. **BLE GATT Server** (`ble_server/`)
   - Advertises services for phone connection
   - Handles scan data reads
   - Receives control commands (start scan, set channel)
   - Streams PCAP data
   - Syncs vpet state
   - Sends/receives encrypted messages

10. **Power Management** (`power/`)
    - Active mode (continuous scanning, ~200mA)
    - Balanced mode (periodic scanning)
    - Power-save mode (~20mA, periodic mesh beaconing)
    - Battery level tracking
    - Sleep/wake scheduling

11. **Storage** (`storage/`)
    - LittleFS for local logging
    - Persistent settings (WiFi creds, pairing keys, vpet state)
    - Session caching

### Mobile App (BLE Queen Bee)

**Layers:**

1. **BLE Service** (`services/ble_service.dart`)
   - Connection management
   - GATT characteristic read/write
   - Real-time data sync

2. **Data Models** (`models/`)
   - BEE (connected device, stats, battery)
   - Network (SSID, MAC, RSSI, security)
   - Message (encrypted chat)
   - VPet (personality, mood)

3. **Screens**
   - Home/dashboard (swarm overview)
   - Network graph (interactive visualization)
   - VPet (character + mood display)
   - Chat (encrypted messaging)
   - Settings (scan params, power mode, etc.)

4. **Widgets** (`widgets/`)
   - BEE character renderer
   - Network card displays
   - RSSI heatmap
   - Stats panels

### Optional: LoRa Module

When WIO SX1262 is connected:
- Extends gossip mesh range (up to 10km vs. 100m ESP-NOW)
- Acts as relay hub for dense swarms
- Gracefully disabled if absent (firmware detects on boot)

## Data Flow

### Network Discovery → Gossip

```
BEE #1 WiFi Scan
  ├─ Finds SSID "Cafe-Guest", MAC XX:XX:XX
  ├─ Records RSSI -45dBm, Channel 6
  ├─ Creates scan message
  └─ Broadcasts via ESP-NOW
       │
BEE #2 (neighbor)
  ├─ Receives message
  ├─ Deduplicates (is this new?)
  ├─ Stores locally
  ├─ Relays to BEE #3 (TTL--)
  └─ Updates BLE GATT for phone
       │
Phone (connected to BEE #2)
  ├─ Reads updated scan characteristic
  ├─ Shows "Cafe-Guest" on network graph
  └─ Increments Queen mood
```

### Threat Alert → Swarm Reaction

```
BEE #1 detects deauth flood
  ├─ Creates threat message
  ├─ Broadcasts via ESP-NOW
  ├─ Updates own vpet (Threat Sense ↑)
  └─ Decreases Resonance (less social mood)
       │
BEE #2 receives alert
  ├─ Stores threat
  ├─ Relays to neighbors
  ├─ Updates own vpet (mood infection from #1)
  └─ Broadcasts CSI motion alert if triggered
       │
Phone (Queen)
  ├─ Receives threat from both BEEs
  ├─ Displays alert on map
  ├─ VPet reacts (alarmed emoji)
  └─ Updates leaderboard
```

### Encrypted Message → Cross-Swarm Comms

```
User #1 phone app
  ├─ Scans QR code from User #2 BEE
  ├─ Establishes shared session key
  ├─ Types message in chat UI
  └─ Phone encrypts + sends to BEE #1
       │
BEE #1 (User #1)
  ├─ Receives encrypted message
  ├─ Adds routing header (recipient = User #2 BEE MAC)
  ├─ Broadcasts via ESP-NOW
  └─ Relays via neighbors if out of direct range
       │
BEE #2 (User #2)
  ├─ Receives encrypted packet
  ├─ Checks if it's for me (recipient MAC matches)
  ├─ Decrypts with shared key
  └─ Buffers message, notifies phone
       │
User #2 phone
  ├─ Reads message from BEE #2
  ├─ Decrypts + displays in chat UI
  └─ User can reply (repeats cycle)
```

## Modularity & Extension Points

### Adding a New Feature

Example: "WiFi deauthentication detection"

```cpp
// 1. Create new module
firmware/src/threat_detection/deauth_detector.h

// 2. Implement detection logic
void deauth_detector_init();
void deauth_detector_update();
// Exports: deauth_threat_t* deauth_get_alerts();

// 3. Register with mesh in src/mesh/gossip.cpp
#include "threat_detection/deauth_detector.h"
// In loop: if (deauth_detector_update()) {
//   broadcast_threat_alert(THREAT_DEAUTH_FLOOD, ...);
// }

// 4. Update PROTOCOL.md with new threat type (0x02)

// 5. Mobile app reads threat messages and renders UI
```

No changes needed to:
- WiFi scanner (independent)
- VPet system (just receives threat context)
- BLE server (passes through threat messages)

## Performance & Constraints

**Flash (16MB):** ~12MB available (4MB reserved for boot/OTA)
- Firmware binary: ~2-3MB
- LittleFS: ~4MB (log buffering, settings)
- Headroom: ~5MB (future features)

**PSRAM (8MB):** 
- Active buffers: ~2MB (mesh queue, scan results, PCAP buffer)
- Available: ~6MB

**Radio bandwidth:**
- WiFi + BLE concurrent: No (time-multiplexed by radio)
- ESP-NOW: ~1Mbps effective (with encryption/retry)
- LoRa: ~50-250 kbps (depends on spreading factor)

**Power:**
- Active scanning: ~200mA (WiFi + BLE)
- Idle with mesh: ~50mA
- Power-save (beaconing only): ~20mA
- Sleep: ~10mA

## Error Handling

**Mesh reliability:**
- No guaranteed delivery (gossip is best-effort)
- Duplicate handling via message IDs
- Timeouts + retry for critical commands (not in MVP)

**Phone disconnection:**
- BEE continues scanning/mesh independently
- Resync when phone reconnects
- Local logging for replay

**Encryption key loss:**
- Fall back to plaintext (user re-pairs via QR)
- Optionally warn on insecure comms

---

See [`PROTOCOL.md`](PROTOCOL.md) for message formats and [`../firmware/README.md`](../firmware/README.md) for build details.
