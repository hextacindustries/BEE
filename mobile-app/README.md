# PROJECT BEE — Mobile App

Queen Bee controller for the swarm. Connects via BLE to individual BEEs, aggregates swarm data, and displays network visualizations with a gamified vpet UI.

## Framework

**TBD** — Flutter, React Native, or native (iOS/Android)?

## Features

- 📱 BLE connection to individual BEEs
- 👑 Queen Bee aggregation of swarm status
- 🌐 Network graph visualization (interactive, draggable)
- 📊 RSSI heatmaps
- 🔴 Live threat alerts
- 💬 Encrypted swarm messaging (QR code pairing)
- 🐝 VPet UI with personality/mood display
- 🔋 Battery indicator for each connected BEE
- ⚙️ Scan control (start/stop, channel hopping, intensity)
- 📈 Leaderboard/stats (post-launch)

## Build & Run

```bash
# TBD based on framework choice
```

## Project Structure

```
mobile-app/
├── src/
│   ├── screens/
│   │   ├── home.dart              # Main dashboard
│   │   ├── ble_connection.dart    # BLE pairing/connection
│   │   ├── network_graph.dart     # Network visualization
│   │   ├── vpet.dart              # VPet display & interaction
│   │   ├── chat.dart              # Encrypted messaging
│   │   └── settings.dart          # App configuration
│   ├── widgets/
│   │   ├── bee_character.dart     # VPet rendering
│   │   ├── network_card.dart      # Network display card
│   │   └── stats_display.dart     # Queen Bee stats
│   ├── services/
│   │   ├── ble_service.dart       # BLE communication
│   │   ├── network_parser.dart    # Parse mesh data
│   │   └── encryption.dart        # Decrypt messages
│   └── models/
│       ├── bee.dart               # BEE data model
│       ├── network.dart           # Network data model
│       └── message.dart           # Message model
├── pubspec.yaml                   # Dependencies (if Flutter)
└── README.md
```

## BLE Protocol

**GATT Services TBD** — Define:
- Characteristic for scan data
- Characteristic for control commands
- Characteristic for PCAP streaming
- Characteristic for vpet state
- Characteristic for battery level

## VPet UI

Queen Bee displays:
- Aggregate swarm mood
- Total networks discovered
- Active threat count
- Connected BEE count
- Animated character reaction to events

## Contributing

See [`CONTRIBUTING.md`](../CONTRIBUTING.md). New features should be modular and not break existing BLE communication.

---

Built for DEFCON 2026 🐝
