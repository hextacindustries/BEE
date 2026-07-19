# PROJECT BEE — Firmware

Modular C++ firmware for ESP32 S3. Each feature is a self-contained subsystem with clean interfaces.

## Build & Flash

Framework: **dual `arduino, espidf`** (Arduino ergonomics over the full ESP-IDF
surface). Entry point is `setup()/loop()` via `CONFIG_AUTOSTART_ARDUINO`.

> **Path gotcha (Windows):** ESP-IDF's build rejects spaces in the project path,
> and the repo lives under `...\PROJECT BEE\`. A persistent junction `C:\bee`
> points at the repo; build through it **from PowerShell** (Git Bash resolves the
> junction back to the spaced path and fails). Create it once with
> `New-Item -ItemType Junction -Path C:\bee -Target '<repo root>'`.

```powershell
Set-Location 'C:\bee\firmware'

pio run                     # build
pio run --target upload     # flash via USB-C
pio device monitor          # serial monitor (115200)
```

After editing `sdkconfig.defaults`, delete `sdkconfig.xiao_esp32s3` before
rebuilding so the new defaults take effect.

## Project Structure

```
firmware/
├── src/
│   ├── main.cpp           # Entry point: boots core, then registry
│   ├── core/              # The never-crash runtime (ARCHITECTURE §1)
│   │   ├── bus.*          #   Event Bus — copy-semantics pub/sub over queues
│   │   ├── evt.h          #   evt_t / bee_observation_t POD definitions
│   │   ├── config.*       #   NVS-backed config store
│   │   ├── radio.*        #   modal Radio Manager — sole owner of esp_wifi_*
│   │   ├── rx.*           #   promiscuous RX pump (Core-0 copy-only → ring)
│   │   ├── module.h       #   bee_module_t interface every feature implements
│   │   └── registry.*     #   static module table (one line = one feature)
│   ├── proto/             # Shared serializers
│   │   └── tlv.*          #   ONE TLV vocab for BLE ScanStream + gossip
│   ├── mod/               # Feature modules — each deletable in isolation
│   │   ├── wifi_enum/     #   promiscuous hop → PSRAM dedup → bus  (step 2)
│   │   └── ble_bridge/    #   NimBLE GATT peripheral, Queen link   (step 2)
│   │       └── ...        #   gossip, vpet, pcap, csi, deauth land here next
│   └── ...
├── platformio.ini         # Build config (dual arduino+espidf)
├── sdkconfig.defaults      # IDF config deltas (PSRAM, coexist, partitions)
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
- [x] Core runtime — Event Bus, modal Radio Manager, module registry, config (step 1)
- [x] WiFi enumeration (SSID, MAC, RSSI) — promiscuous hop → PSRAM dedup → bus (step 2)
- [x] BLE GATT server (phone control) — NimBLE peripheral, TLV ScanStream (step 2)
- [x] Network scanning (nmap-like)
- [x] Deauth frame injection (PoC)
- [x] BLE scanning
- [ ] PCAP real-time streaming (USB-C)
- [x] CSI motion detection (step 5)
- [x] ESP-NOW gossip mesh — seen-cache dedup, TTL relay, batched TLV frames (step 3)
- [x] Lightweight encryption — swarm-key AES-128-GCM sealed gossip (step 3)
- [x] VPet system (step 4)
- [x] BadUSB / DuckyScript injection (PoC, dry-run in CDC build; real HID mode v1.1)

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
- [ ] Seamless USB CDC↔HID modal switching (MVP switches via reboot/re-enumeration)
- [ ] HelTec board support

## Configuration

Features are enabled by presence in the module registry, not compile flags. To drop a
feature, delete its `mod/<name>/` folder and its one line in
[`src/core/registry.cpp`](src/core/registry.cpp) — the core still boots. Runtime settings
(home channel, scan intensity, ethics gates) live in the NVS-backed `core/config` store
and are set over BLE (Config characteristic) or at boot defaults.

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
