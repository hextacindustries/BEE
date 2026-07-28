# 🐝 PROJECT BEE — Hexagonal Pentesting Swarm Badge

A modular, open-source security/recon tool disguised as a gamified "bee waifu" vpet that runs on the Seeed Studio Xiao ESP32 S3. Multiple BEEs form a cooperative swarm via ESP-NOW mesh, sharing threat intel and network discoveries through a gossip protocol. Connect via mobile app (BLE) acting as the "Queen Bee" aggregator.

**Status:** Pre-launch development (DEFCON 2026 target)

---

## Features

### MVP (Launch)
- 🔍 **WiFi enumeration** — SSID discovery, MAC collection, RSSI mapping
- 🌐 **Network scanning** — nmap-like port enumeration, alive scans
- 🚨 **Threat detection** — deauth/disassoc flood + rogue-device (Pineapple/KARMA/pwnagotchi/Flipper/skimmer) sniffing
- 🔎 **Find My presence (ambient)** — detects Apple Find My devices nearby and shows an approximate count (not a threat alert; no per-tag attribution)
- 🔵 **BLE scanning** — device discovery and advertisement sniffing
- 📊 **PCAP streaming** — real-time packet capture via USB-C to phone
- 🕸️ **CSI motion detection** — WiFi tripwire using AP beacon signals
- 🐝 **Gossip mesh** — ESP-NOW distributed intelligence sharing (ESP-NOW)
- 🔐 **Encrypted messaging** — Meshtastic-style routable encryption with QR code pairing
- 💕 **VPet system** — gamified personality with Forage, Alertness, Bond, Resonance stats, each tied 1:1 to real telemetry (no permadeath)
- 📱 **Mobile app** — BLE Queen Bee controller with network visualization and swarm status

### Post-Launch (v1.1+)
- DNS sniffing, device fingerprinting, rogue AP detection, MQTT scanning, geolocation, packet-level anomaly detection, raid boss encounter, OTA firmware updates

---

## Hardware

**Required:**
- Seeed Studio Xiao ESP32 S3
- LiPo battery (solder to board pads)
- USB-C cable (for charging and flashing)

**Optional:**
- WIO SX1262 LoRa module (extends mesh range; graceful degradation if absent)

**Specs:**
- 8MB PSRAM, 8MB Flash
- Dual-core processor
- Built-in WiFi (2.4 GHz 802.11 b/g/n) + Bluetooth 5.0 LE
- ~2–4 hours continuous scanning (depends on battery size and power mode)

---

## Getting Started

### Firmware Setup
```bash
# Clone repo
git clone https://github.com/[username]/PROJECT-BEE.git
cd PROJECT-BEE/firmware

# Install PlatformIO
pip install platformio

# Build & flash
pio run --target upload
```

### Mobile App Setup
```bash
cd ../mobile-app
# [Flutter / React Native setup TBD]
```

### 3D Printing
Hexagonal case files in `/hardware/case/` — ready to slice and print.

---

## Architecture

**Modular firmware:** Each feature is self-contained; clean interfaces allow progressive additions without breaking core loop.

**Gossip protocol:** ESP-NOW mesh with encrypted routing. Shares:
- Scan data (SSIDs, MACs, RSSI)
- Threat intel (anomalies, deauth patterns)
- Network fingerprints
- VPet personality info

**Mobile app (BLE):** Queen Bee aggregates swarm status, visualizes networks, controls scanning parameters.

See [`CLAUDE.md`](CLAUDE.md) for detailed architecture and design principles.

---

## Deployment

### DEFCON 2026
- ~50 units distributed grassroots
- Live swarm proof-of-concept
- Optional raid boss encounter (Wasp Queen with HP pool)

### Personal Swarms
- Post-DEFCON: community builds their own swarms
- Firmware supports 3+ BEEs + 1 phone
- All features work independently or in mesh

---

## Development

**Timeline:** 4 weeks to DEFCON (solo dev)

**Approach:** Modular architecture, progressive feature shipping. Ship what's ready, iterate post-launch.

**Contributing:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) for guidelines. All contributions welcome — forks encouraged.

---

## License

MIT License — see [`LICENSE`](LICENSE) for details.

---

## Resources

- **Hardware:** [Seeed Studio Xiao ESP32 S3 Docs](https://wiki.seeedstudio.com/xiao_esp32s3_getting_started/)
- **WiFi/BLE:** [ESP-IDF API Reference](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/)
- **Mesh:** [ESP-NOW Protocol](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/network/esp_now.html)
- **Encryption:** [Reticulum Protocol](https://reticulum.network/) (inspiration)

---

## Media & Updates

Built at DEFCON 2026. Follow for updates & community swarms.

**Questions?** Open an issue or reach out on the community forum.

---

*🐝 making security adorable*
