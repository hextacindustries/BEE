# PROJECT BEE — Firmware

Modular C++ firmware for ESP32 S3. Each feature is a self-contained subsystem with clean interfaces.

## Build & Flash

```bash
# Install PlatformIO (if not already)
pip install platformio

# Build
pio run

# Flash via USB-C
pio run --target upload

# Monitor serial output
pio run --target monitor
```

## Project Structure

```
firmware/
├── src/
│   ├── main.cpp           # Entry point, subsystem initialization
│   ├── wifi_scanner/      # WiFi enumeration, scanning, deauth
│   ├── ble_scanner/       # BLE device discovery
│   ├── network_scanner/   # Network/port scanning (nmap-like)
│   ├── pcap/              # PCAP packet capture (USB-C streaming)
│   ├── csi/               # WiFi CSI motion detection
│   ├── mesh/              # ESP-NOW gossip protocol
│   ├── encryption/        # Lightweight mesh encryption
│   ├── vpet/              # VPet personality & stats
│   ├── ble_server/        # BLE GATT server (phone control)
│   ├── power/             # Power modes, battery management
│   ├── storage/           # LittleFS for local logs
│   └── utils/             # Common utilities
├── lib/                   # External libraries
├── platformio.ini         # Build config
└── partitions.csv         # Flash partition scheme
```

## Modular Architecture

Each subsystem (e.g., `wifi_scanner`, `vpet`, `mesh`) is independent:
- Owns its own state and initialization
- Exposes a clean public API
- Does not depend on other subsystems' internals
- Can be toggled on/off at compile or runtime

This allows:
- Progressive feature additions without refactoring core
- Easy testing and debugging per module
- Community forks can disable features they don't need

## Key Features

### MVP (Launch)
- [x] Project structure
- [ ] WiFi enumeration (SSID, MAC, RSSI)
- [ ] Network scanning (nmap-like)
- [ ] Deauth frame injection (PoC)
- [ ] BLE scanning
- [ ] PCAP real-time streaming (USB-C)
- [ ] CSI motion detection
- [ ] ESP-NOW gossip mesh
- [ ] Lightweight encryption
- [ ] VPet system
- [ ] BLE GATT server (phone control)

### Post-Launch (v1.1+)
- [ ] DNS sniffing
- [ ] Device fingerprinting
- [ ] Rogue AP detection
- [ ] Probe request injection
- [ ] MQTT/CoAP scanning
- [ ] Geolocation
- [ ] Packet-level statistics
- [ ] Bluetooth fuzzing
- [ ] OTA firmware updates
- [ ] HelTec board support

## Configuration

Edit `src/config.h` to toggle features:
```cpp
#define ENABLE_WIFI_SCANNER 1
#define ENABLE_CSI_DETECTION 1
#define ENABLE_MESH 1
#define ENABLE_PCAP_STREAMING 1
// etc.
```

## Power Modes

- **Active scanning** — Continuous WiFi/BLE, high draw (~200mA)
- **Balanced** — Periodic scanning with power-save pauses
- **Power-save** — Minimal activity, periodic ESP-NOW beaconing for mesh participation (~20mA)

Set via BLE app or config.

## Flashing Multiple Units

For DEFCON deployment (~50 units):

```bash
# Flash one unit
pio run --target upload

# Repeat for each connected board (or use a jig)
```

## Debugging

```bash
# Serial monitor with timestamps
pio run --target monitor

# Enable verbose logging
# Add to platformio.ini:
# build_flags = -DDEBUG_VERBOSE

# Check heap/memory
# Serial output shows free heap at startup and in loop
```

## Contributing

See [`CONTRIBUTING.md`](../CONTRIBUTING.md) for guidelines. New features should:
1. Be a self-contained module
2. Export a clean public API
3. Have minimal dependencies on other modules
4. Include comments explaining non-obvious behavior

---

Built for DEFCON 2026 🐝
