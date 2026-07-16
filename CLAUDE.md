# PROJECT BEE — Hexagonal Pentesting Badge Swarm

## Vision
A modular, open-source security/recon tool disguised as a gamified "bee waifu" vpet that runs on Seeed Studio Xiao ESP32 S3. Multiple BEEs form a cooperative swarm via ESP-NOW mesh, sharing threat intel and network discoveries through a gossip protocol. Mobile app connects via BLE and acts as the "Queen Bee" aggregator. Optional LoRa module extends range. Launch product at DEFCON 2026 (4 weeks out), selling/distributing grassroots to create a live swarm proof-of-concept.

## Hardware
- **Primary:** Seeed Studio Xiao ESP32 S3 (8MB PSRAM, 8MB Flash, dual-core, USB-C charging via onboard battery pads)
- **Optional:** WIO SX1262 LoRa module (pops on, no soldering required; graceful degradation if absent)
- **Power:** LiPo battery soldered to Xiao pads; few hours continuous scan, longer in power-save mode
- **Form Factor:** 3D-printed hexagonal case, keychain/lanyard badge style (~50 units for DEFCON)
- **Charging:** USB-C native

## Core MVP (Launch at DEFCON)
Must ship day one:
1. **WiFi enumeration** — SSID discovery, MAC collection, RSSI mapping, channel analysis
2. **Network connection + nmap-like scanning** — auto-connect to open networks (optional/toggleable), full port enumeration + quick alive scans
3. **Deauthentication frames** — proof-of-concept, ethical controls
4. **BLE scanning** — device discovery and advertisement sniffing
5. **Packet capture (PCAP)** — real-time streaming via USB-C to phone (avoids 8MB flash limit)
6. **CSI motion detection** — passive WiFi tripwire using AP beacon signals, real-time alerts, toggleable
7. **Gossip mesh** (ESP-NOW) — distributed intelligence sharing:
   - Scan data (SSIDs, MACs, RSSI)
   - Threat intel (anomalies, deauth patterns)
   - Network fingerprints (rogue AP heuristics)
   - VPet personality/mood info
8. **Lightweight encrypted messaging** — Meshtastic-style routable encryption, QR code friend pairing for identity
9. **VPet system** — 4 stats max (Alertness, Threat Sense, Courage, Resonance), **no permadeath** (stasis/amber mechanics: dormant BEEs gain no experience but never fail)
10. **Mobile app (BLE)** — Queen Bee aggregator, real-time scan display, network graph viz, RSSI heatmaps, swarm status, control panel (start/stop scans, channel hopping, intensity), battery indicator, vpet interaction

## Optional v1.0 (ship if ready; not launch-blocking)
- **BadUSB / HID injection** — DuckyScript keystroke injection via the Xiao's native USB-OTG (no external ATmega, unlike Marauder 7). USB is a modal resource: CDC-ACM (PCAP) ↔ HID (BadUSB) are mutually exclusive, selected by an `usb.mode` NVS flag. Ships disabled with a per-session arm gate (same ethics model as deauth); DuckyScript payloads stored in LittleFS; can be armed/triggered over BLE from the phone while plugged into a target. See ARCHITECTURE.md §2.13.

## Post-Launch Features (v1.1+)
Progressively add during dev; ship what's ready by DEFCON:
- DNS sniffing (on connected networks)
- Device fingerprinting (RF signatures / beacon patterns)
- Rogue AP detection (advanced heuristics)
- Probe request injection (targeted SSID discovery)
- MQTT/CoAP IoT scanning
- Geolocation (SSID + RSSI database lookup)
- Packet-level statistics (anomaly detection)
- Bluetooth fuzzing (malformed BLE packets)
- Raid boss encounter (Wasp Queen; swarm cooperatively damages it based on vpet stats)
- OTA firmware updates via BLE
- Leaderboard/stats dashboard (web + local display)
- HelTec WiFi LoRa V3/4 board support

## Architecture Principles
- **Modular firmware:** Each feature is a self-contained module; clean interfaces between components; no hard dependencies
- **Graceful degradation:** LoRa optional, features toggle on/off without breaking core loop
- **Open-source from day one:** Public repo, encourage community forks/customization
- **Extensible protocol:** Gossip format supports future payloads (new threat types, stats, etc.)
- **Low power design:** Power-save mode with periodic ESP-NOW beaconing for mesh participation
- **USB-C first:** PCAP streaming, firmware flashing, config updates all via USB-C

## Development Constraints
- **Solo developer** (user is solo)
- **4 weeks to DEFCON** (hard deadline 2026-07-15 + ~4 weeks)
- **Manual flashing:** Each of ~50 units flashed via USB-C (not a bottleneck)
- **8MB flash constraint:** Use LittleFS for logs, stream PCAPs to phone
- **BLE MTU limits:** Scan results ship in batches, compression/pagination needed
- **Dense RF environment:** DEFCON has high WiFi traffic; adaptive channel selection helps
- **Ethical/legal:** Passive or user-consented active scanning; deauth in test mode; Goons monitoring venue

## Game/Tool Ratio
**30% gamification / 70% security tool** — it's a hacker dressed as a bee waifu, not the other way around.

## VPet System Detail
- **No permadeath:** BEEs enter stasis ("encased in amber") if neglected for extended periods
- **Stasis behavior:** No stat gains, no activity, no guilt; can "break out" anytime
- **Stats (4 max):**
  - **Alertness** — scan frequency/responsiveness (tied to network discovery rate)
  - **Threat Sense** — anomaly detection capability (helps identify rogue APs, suspicious traffic)
  - **Courage** — aggressiveness (deauth willingness, raid boss damage)
  - **Resonance** — swarm influence (gossip propagation speed, mood contagion across BEEs)
- **Stat gains:** Active scanning, network discoveries, threat detections, swarm proximity, user interaction
- **Queen Bee aggregation:** Phone app reflects the swarm's collective mood/status
- **Mood infection:** BEE mood influences nearby swarm members via gossip

## DEFCON Deployment Model
- **Grassroots distribution:** ~50 units handed out/sold from backpack
- **Live swarm proof-of-concept:** Everyone's Queen phone gets "JUICED" with collective intelligence
- **Raid boss encounter:** Optional Wasp Queen node with HP pool that the swarm attacks together
- **Media/hype:** Live word-of-mouth + social media; no pre-con campaign required (just ship great product)
- **Self-imposed limits:** Respect Goons monitoring, operate in designated demo areas if needed

## Post-DEFCON Plans
- Release all firmware + app code open-source
- Supply raid boss firmware for community fun
- Accept community contributions & forks
- Support customer-built personal swarms

## Key Technical Notes
- **CSI implementation:** Already proven working; passive listening to AP beacons for tripwire detection
- **Encryption:** Lightweight (not TLS); must fit ESP-NOW MTU (~250 bytes); Reticulum-inspired approach
- **Gossip protocol:** Timestamp + origin tracking to avoid loops; novelty-only sharing to reduce chatter; configurable relay logic for mesh scaling
- **BLE pairing:** QR code exchange via phone app (no manual key entry)
- **Power model:** Continuous scanning ~2–4 hours; power-save mode extends with periodic beaconing
- **LoRa optional:** Firmware detects module on boot; LoRa-equipped BEEs act as relay hubs for gossip across large venues

## Success Metrics
- At DEFCON: Minimum 3–5 BEEs in active swarm, live gossip/coordination demonstrated
- Post-DEFCON: Positive community feedback, forks/customizations, repeat customers building personal swarms

---

*Last updated: 2026-07-15. Built incrementally; features ship as ready.*
