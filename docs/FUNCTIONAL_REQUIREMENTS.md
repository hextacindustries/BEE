# PROJECT BEE — Functional Requirements & Development Roadmap

## Overview

Solo dev, 4-week sprint to DEFCON. Ship what's ready; iterate post-launch.

**Approach:** Build MVP core first, add features progressively, test continuously on hardware.

---

## Phase 1: Core Mesh & Scanning (Weeks 1–2)

**Goal:** Get a basic BEE scanning networks and communicating via mesh.

### F1.1: WiFi Enumeration (MUST HAVE)
- **Description:** Passive WiFi scanning (SSID, MAC, RSSI, channel)
- **Complexity:** Low
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/wifi_scanner/`
- **Dependencies:** None
- **Test:** Serial output shows discovered networks
- **Priority:** CRITICAL (other features depend on this)

### F1.2: BLE Scanning (MUST HAVE)
- **Description:** Passive BLE device discovery + advertisement sniffing
- **Complexity:** Low
- **Effort:** ~2 days
- **Subsystem:** `firmware/src/ble_scanner/`
- **Dependencies:** None
- **Test:** Serial shows BLE devices with UUIDs
- **Priority:** CRITICAL

### F1.3: ESP-NOW Mesh Init (MUST HAVE)
- **Description:** BEE-to-BEE neighbor discovery, peer pairing, basic message tx/rx
- **Complexity:** Medium
- **Effort:** ~4 days
- **Subsystem:** `firmware/src/mesh/`
- **Dependencies:** None
- **Test:** Two BEEs discover each other, exchange raw packets
- **Priority:** CRITICAL (foundation for swarm)

### F1.4: Gossip Protocol MVP (MUST HAVE)
- **Description:** Broadcast scan data (SSID, MAC, RSSI) to mesh; dedup by message ID
- **Complexity:** Medium
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/mesh/gossip.cpp`
- **Dependencies:** F1.1, F1.2, F1.3
- **Test:** Run two BEEs, one scans, other sees result via gossip
- **Priority:** CRITICAL

### F1.5: BLE GATT Server (MUST HAVE)
- **Description:** Phone connects via BLE, reads scan data characteristic
- **Complexity:** Medium
- **Effort:** ~4 days
- **Subsystem:** `firmware/src/ble_server/`
- **Dependencies:** F1.1, F1.4
- **Test:** Phone app connects, displays discovered networks
- **Priority:** CRITICAL (no phone control = no demo)

**Phase 1 Checkpoint:** Two BEEs scanning + gossiping, phone sees results. ~16 days.

---

## Phase 2: VPet + Control (Weeks 2–3)

**Goal:** Add personality layer and basic phone control.

### F2.1: VPet Stats System (MUST HAVE)
- **Description:** 4 stats (Forage, Alertness, Bond, Resonance), each 1:1 with a real driver; stasis mechanics
- **Complexity:** Low
- **Effort:** ~2 days
- **Subsystem:** `firmware/src/vpet/`
- **Dependencies:** None
- **Test:** Stats increment on scan, persist across reboot, enter stasis if idle
- **Priority:** HIGH

### F2.2: VPet Mood Calculation (MUST HAVE)
- **Description:** Derive mood from stats + activity; mood contagion via gossip
- **Complexity:** Medium
- **Effort:** ~2 days
- **Subsystem:** `firmware/src/vpet/mood.cpp`
- **Dependencies:** F2.1, F1.4
- **Test:** Active BEE happy, idle BEE sad, gossip spreads mood changes
- **Priority:** HIGH

### F2.3: Mobile App — Basic UI (MUST HAVE)
- **Description:** Queen Bee home screen (swarm status, total networks, mood display)
- **Complexity:** Medium-High
- **Effort:** ~5 days (depends on framework choice)
- **Subsystem:** `mobile-app/src/screens/home.dart`
- **Dependencies:** F1.5, F2.1, F2.2
- **Test:** Phone shows aggregated swarm data live
- **Priority:** CRITICAL

### F2.4: BLE Control Commands (MUST HAVE)
- **Description:** Phone sends commands (start scan, set channel, power mode)
- **Complexity:** Medium
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/ble_server/` + `mobile-app/src/services/ble_service.dart`
- **Dependencies:** F1.5
- **Test:** Toggle scan on/off from phone; firmware responds
- **Priority:** HIGH

### F2.5: Battery Level Reporting (MUST HAVE)
- **Description:** BEE reports battery % to phone via BLE
- **Complexity:** Low
- **Effort:** ~1 day
- **Subsystem:** `firmware/src/power/`
- **Dependencies:** F1.5
- **Test:** Phone shows battery %, updates as device drains
- **Priority:** HIGH

**Phase 2 Checkpoint:** Playable vpet swarm, phone control working. ~13 days total (~29 days cumulative).

---

## Phase 3: Security Features (Weeks 3–4)

**Goal:** Add network scanning and threat detection.

### F3.1: Network Scanning — Alive Detection (HIGH PRIORITY)
- **Description:** Connect to network (open or pre-configured), ping/ARP to find live hosts
- **Complexity:** Medium
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/network_scanner/`
- **Dependencies:** F1.1
- **Test:** Connect to test AP, report active devices
- **Priority:** LAUNCH (nmap-like feature)

### F3.2: Network Scanning — Port Enumeration (MEDIUM PRIORITY)
- **Description:** TCP port scan on discovered hosts
- **Complexity:** Medium-High
- **Effort:** ~4 days
- **Subsystem:** `firmware/src/network_scanner/port_scan.cpp`
- **Dependencies:** F3.1
- **Test:** Scan a test server, report open ports
- **Priority:** LAUNCH (ship if time allows)

### F3.3: Deauth Frame Injection PoC (HIGH PRIORITY)
- **Description:** Send deauth frames to test target (proof-of-concept, requires consent)
- **Complexity:** Low-Medium
- **Effort:** ~2 days
- **Subsystem:** `firmware/src/wifi_scanner/deauth.cpp`
- **Dependencies:** F1.1
- **Test:** Deauth a test device, verify it disconnects
- **Priority:** LAUNCH (impressive demo)

### F3.4: CSI Motion Detection (MUST HAVE)
- **Description:** Passive WiFi CSI from nearby APs; tripwire alerts
- **Complexity:** Medium (you've done this before)
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/csi/`
- **Dependencies:** None
- **Test:** Motion in front of AP triggers alert
- **Priority:** LAUNCH

### F3.5: Lightweight Encryption — Mesh (MUST HAVE)
- **Description:** AES-128-GCM (authenticated) for gossip payloads; pre-shared swarm key
- **Complexity:** Medium
- **Effort:** ~4 days
- **Subsystem:** `firmware/src/encryption/`
- **Dependencies:** F1.3, F1.4
- **Test:** Mesh messages encrypted; plaintext dump shows garbage
- **Priority:** LAUNCH

### F3.6: QR Code Pairing (MUST HAVE)
- **Description:** Each BEE's identity (X25519 public key + short_id) renders as a QR on the phone it's linked to; the *other* person's phone camera scans it and provisions the peer key to their BEE over BLE. Phone is the courier — the standard Xiao has no camera or screen (Sense features are out of scope for v1.0).
- **Complexity:** Medium
- **Effort:** ~4 days (in-app QR gen + camera scan, BLE key provisioning)
- **Subsystem:** `mobile-app/` (QR display + camera scan) + `firmware/src/crypto/` (peer key store, provisioned via BLE)
- **Dependencies:** F1.5, F3.5
- **Test:** Phone A shows its BEE's QR, Phone B scans it, both BEEs store the peer key; sealed gossip verifies between the paired BEEs
- **Priority:** LAUNCH

### F3.7: Encrypted Messaging (MUST HAVE)
- **Description:** Person-to-person chat via mesh relay (Meshtastic-style)
- **Complexity:** Medium
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/mesh/messaging.cpp`
- **Dependencies:** F3.5, F3.6
- **Test:** Two phones send messages through their BEEs
- **Priority:** LAUNCH

### F3.8: PCAP Streaming (USB-C) (HIGH PRIORITY)
- **Description:** Real-time packet capture to phone via USB-C (no local buffering)
- **Complexity:** Medium-High
- **Effort:** ~4 days
- **Subsystem:** `firmware/src/pcap/`
- **Dependencies:** None
- **Test:** USB-C connects, live packets stream to computer
- **Priority:** LAUNCH (if time allows)

### F3.9: Threat Detection — Rogue AP (MEDIUM PRIORITY)
- **Description:** Heuristics for fake hotspots (beacon patterns, SSID clones)
- **Complexity:** Medium
- **Effort:** ~3 days
- **Subsystem:** `firmware/src/threat_detection/`
- **Dependencies:** F1.1, F1.4
- **Test:** Spoof network, BEE flags it as suspicious
- **Priority:** POST-LAUNCH (v1.1)

### F3.10: Threat Detection — Deauth Floods (MEDIUM PRIORITY)
- **Description:** Monitor for deauth spam patterns; alert mesh
- **Complexity:** Low
- **Effort:** ~2 days
- **Subsystem:** `firmware/src/threat_detection/`
- **Dependencies:** F1.1, F1.4
- **Test:** Send deauth flood, BEE detects and gossips alert
- **Priority:** POST-LAUNCH (v1.1)

### F3.11: BadUSB / DuckyScript Engine (OPTIONAL v1.0)
- **Description:** DuckyScript parser and keystroke injection framework. **v1.0 ships as audited dry-run engine** (parses, logs the keystrokes it would send, no actual HID injection). Real HID keystroke injection requires TinyUSB/HID build (deferred to v1.1; see ARCHITECTURE §2.13).
- **Complexity:** Low (v1.0 dry-run); Medium (v1.1 real HID build)
- **Effort:** ~2-3 days (v1.0 dry-run engine)
- **Subsystem:** `firmware/src/mod/badusb/`
- **Dependencies:** F1.5 (BLE trigger), core USB-mode arbitration (CDC↔HID)
- **Test (v1.0):** Load a benign DuckyScript via BLE, check serial logs for parsed keystrokes (WARN level); confirm arm gate (`CFG_BADUSB_ARMED`) requires local-only config
- **Priority:** OPTIONAL v1.0 (independent, cuttable; ships disabled + per-session arm gate like deauth; not on the critical path)

**Phase 3 Checkpoint:** Full security toolkit, encrypted mesh. ~24 days total (~53 days cumulative). *(F3.11 BadUSB is +2-3 days, optional, not counted in the critical-path total.)*

---

## Phase 4: Mobile App Polish (Final Week)

**Goal:** Finished product demo-ready.

### F4.1: Network Graph Visualization (HIGH PRIORITY)
- **Description:** Interactive draggable network topology (nodes = devices/APs, edges = connections)
- **Complexity:** Medium-High
- **Effort:** ~4 days
- **Subsystem:** `mobile-app/src/screens/network_graph.dart`
- **Dependencies:** F2.3
- **Test:** Graph updates live as swarm discovers networks
- **Priority:** LAUNCH (impressive to watch)

### F4.2: RSSI Heatmap (MEDIUM PRIORITY)
- **Description:** Color-coded signal strength map (red = weak, green = strong)
- **Complexity:** Medium
- **Effort:** ~3 days
- **Subsystem:** `mobile-app/src/screens/heatmap.dart`
- **Dependencies:** F1.1, F2.3
- **Test:** Walk around venue, heatmap updates
- **Priority:** LAUNCH (if time)

### F4.3: VPet Character Rendering (HIGH PRIORITY)
- **Description:** Cute animated bee character reacting to swarm events
- **Complexity:** Medium (art + animation)
- **Effort:** ~5 days
- **Subsystem:** `mobile-app/src/widgets/bee_character.dart`
- **Dependencies:** F2.1, F2.2
- **Test:** Character animates, reacts to threats
- **Priority:** LAUNCH (core to appeal)

### F4.4: Stats Display + Leaderboard Mock (MEDIUM PRIORITY)
- **Description:** Show per-BEE stats, total networks discovered, threat count
- **Complexity:** Low
- **Effort:** ~2 days
- **Subsystem:** `mobile-app/src/screens/stats.dart`
- **Dependencies:** F2.1, F4.1
- **Test:** Stats display updates live
- **Priority:** LAUNCH (if time)

### F4.5: Encrypted Chat UI (HIGH PRIORITY)
- **Description:** Phone displays incoming/outgoing messages from other users' BEEs
- **Complexity:** Low
- **Effort:** ~2 days
- **Subsystem:** `mobile-app/src/screens/chat.dart`
- **Dependencies:** F3.7
- **Test:** Send message from phone A, receive on phone B
- **Priority:** LAUNCH (if time)

**Phase 4 Checkpoint:** Polished, impressive demo. ~16 days total (~69 days cumulative).

---

## Optional: Post-Launch Features (v1.1+)

Ship these if there's time, or post-DEFCON:

| Feature | Effort | Priority |
|---------|--------|----------|
| Raid boss encounter | 5-7 days | HIGH (community fun) |
| DNS sniffing | 3 days | MEDIUM |
| Device fingerprinting | 4 days | MEDIUM |
| Probe injection | 2 days | LOW |
| MQTT/CoAP scanning | 3 days | LOW |
| Geolocation | 3 days | MEDIUM |
| Packet-level stats | 4 days | LOW |
| BLE fuzzing | 3 days | LOW |
| OTA firmware updates | 5 days | MEDIUM |
| HelTec board support | 3 days | MEDIUM |

---

## Development Priority Matrix

### Must-Have Launch (Critical Path)
1. **F1.1** WiFi enumeration — 3 days
2. **F1.2** BLE scanning — 2 days
3. **F1.3** ESP-NOW mesh init — 4 days
4. **F1.4** Gossip protocol — 3 days
5. **F1.5** BLE GATT server — 4 days
6. **F2.1** VPet stats — 2 days
7. **F2.2** VPet mood — 2 days
8. **F2.3** Mobile app home screen — 5 days
9. **F2.4** BLE control — 3 days
10. **F2.5** Battery level — 1 day
11. **F3.3** Deauth PoC — 2 days
12. **F3.4** CSI motion detection — 3 days
13. **F3.5** Mesh encryption — 4 days
14. **F3.6** QR pairing — 5 days
15. **F3.7** Encrypted messaging — 3 days
16. **F4.3** VPet character — 5 days

**Critical path total: ~52 days** (fits in 4 weeks + buffer if you can focus full-time)

### Ship If Time (High Priority)
- **F3.1** Network alive detection — 3 days
- **F3.2** Port enumeration — 4 days
- **F3.8** PCAP streaming — 4 days
- **F4.1** Network graph — 4 days
- **F4.5** Chat UI — 2 days

### Nice-to-Have (Time Permitting)
- **F4.2** RSSI heatmap — 3 days
- **F4.4** Stats leaderboard — 2 days
- Threat detection (rogue AP, deauth flood) — 5 days combined

---

## Weekly Breakdown (Suggested)

### Week 1: Core Mesh
- F1.1, F1.2, F1.3, F1.4 ✓
- Two BEEs talking, serial output proves mesh works
- **Hardware test:** Verify on real devices

### Week 2: Phone + VPet
- F1.5, F2.1, F2.2, F2.3, F2.4, F2.5 ✓
- Phone connects, shows aggregated swarm data
- VPet alive and responding
- **Hardware test:** Phone + BEE real-time sync

### Week 3: Security + Encryption
- F3.3, F3.4, F3.5, F3.6, F3.7 ✓
- Deauth works, CSI alerts, encryption proven
- QR pairing + messaging tested
- **Hardware test:** Multi-BEE messaging chain

### Week 4: Polish + Optional
- F4.3 + time-permitting features (F3.1, F3.2, F3.8, F4.1, F4.5)
- Character animation, network visualization
- PCAP streaming if possible
- **Hardware test:** Full DEFCON scenario (50 BEEs, multi-phone, raid boss sim)

---

## Testing Strategy

**Per feature:** Serial output + hardware verification (not just tests)
**Integration:** Test on 2–3 real BEEs + 1 phone before each phase
**Stress:** Simulate DEFCON conditions (dense WiFi, many BEEs, mesh congestion)
**Regression:** Previous features still work after new additions

---

## Risk Flags

🚩 **Tight timeline:** 4 weeks for solo dev is aggressive. Prioritize ruthlessly.
- If F3 features slip, move to v1.1 post-DEFCON.
- Phone app UI (F2.3, F4.3) could be the critical bottleneck depending on framework.

🚩 **Hardware dependencies:** Need real Xiao boards + LoRa modules to test mesh range, power draw.
- Simulate locally early; validate on hardware ASAP.

🚩 **Encryption complexity:** AES + key exchange is non-trivial. Start early (F3.5), test thoroughly.

🚩 **Mobile app framework:** TBD. Choice affects F2.3 timeline significantly.
- Flutter: ~5 days. React Native: ~6 days. Native: ~8 days.
- Recommend Flutter for speed.

🚩 **PCAP streaming (F3.8):** Real-time USB-C streaming is complex. Move to v1.1 if needed.

---

## Definition of Done

**Launch day (DEFCON):**
- ✅ 50 BEEs flashed, tested, in cases
- ✅ Phone app running on iOS/Android
- ✅ Live demo: 3–5 BEEs discovering networks, gossiping
- ✅ Encrypted messaging working
- ✅ VPet personality visible
- ✅ Deauth PoC demonstrated (controlled environment)

**Nice to have:**
- ✅ Network graph visualization
- ✅ PCAP streaming
- ✅ Raid boss mock (hand-waved if needed)

---

See [`../CLAUDE.md`](../CLAUDE.md) for project vision and constraints.
See [`PROTOCOL.md`](PROTOCOL.md) for message specs.
See [`ARCHITECTURE.md`](ARCHITECTURE.md) for system design.
