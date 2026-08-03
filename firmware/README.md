# PROJECT BEE — Firmware (shared source tree)

Modular C++ firmware for ESP32 S3. Each feature is a self-contained subsystem with clean interfaces.

> **This directory is no longer a build on its own.** The dual `arduino, espidf`
> build was **retired 2026-07-21**. `firmware/src/` (core/, proto/, and the trivial
> modules) is now the **shared source tree** that the pure-ESP-IDF build in
> **[`../firmware-idf/`](../firmware-idf/)** compiles directly (see
> `firmware-idf/src/CMakeLists.txt`). `main.cpp` and the NimBLE modules
> (`ble_bridge`, `ble_scan`) are forked under `firmware-idf/src/` — only
> `mod/ble_bridge/ble_uuids.h` remains shared here.

## Build & Flash

Build the pure-IDF firmware (`framework = espidf`, env `xiao_esp32s3_idf`).

> **Path gotcha (Windows):** ESP-IDF's build rejects spaces in the project path,
> and the repo lives under `...\PROJECT BEE\`. A persistent junction `C:\bee`
> points at the repo; build through it **from PowerShell** (Git Bash resolves the
> junction back to the spaced path and fails). Create it once with
> `New-Item -ItemType Junction -Path C:\bee -Target '<repo root>'`.

```powershell
Set-Location 'C:\bee\firmware-idf'

pio run                     # build
pio run --target upload     # flash via USB-C
pio device monitor          # serial monitor (115200)
pio run -t fullclean        # after deleting/renaming a globbed shared source
```

After editing `firmware-idf/sdkconfig.defaults`, delete `sdkconfig.xiao_esp32s3_idf`
before rebuilding so the new defaults take effect.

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
│   │       └── ...        #   gossip, vpet, pcap, csi land here next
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
- [x] Threat detection — deauth/disassoc flood + rogue-device sniffing (anomaly records)
- [x] BLE scanning
- [x] PCAP capture → microSD — promiscuous capture → `/pcaps/*.pcap` (step 5)
- [x] CSI motion detection (step 5)
- [x] ESP-NOW gossip mesh — seen-cache dedup, TTL relay, batched TLV frames (step 3)
- [x] Lightweight encryption — swarm-key AES-128-GCM sealed gossip (step 3)
- [x] VPet system (step 4)
- [ ] Persistence engine (`mod/persist`, "Shadow Detection") — built, **de-registered for the
      DEFCON launch build** (commented out in `src/core/registry.cpp`; re-enable by uncommenting)
      (see [`docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md`](../docs/superpowers/specs/2026-07-27-cyt-rollback-defcon-design.md))

### Post-Launch (v1.1+)
- [ ] DNS sniffing
- [ ] Device fingerprinting
- [ ] Rogue AP detection
- [ ] MQTT/CoAP scanning
- [ ] Geolocation
- [ ] Packet-level statistics
- [ ] OTA firmware updates
- [ ] HelTec board support

## Configuration

Features are enabled by presence in the module registry, not compile flags. To drop a
feature, delete its `mod/<name>/` folder and its one line in
[`src/core/registry.cpp`](src/core/registry.cpp) — the core still boots. Runtime settings
(home channel, scan intensity, ethics gates) live in the NVS-backed `core/config` store
and are set over BLE (Config characteristic) or at boot defaults.

## Command & Control Surface (BLE)

> **The serial port is output-only.** `main.cpp` prints a boot banner, a 5-second
> heartbeat, and per-module `status()` JSON — it does **not** read commands. All
> control comes over **BLE**, through the `ble_bridge` GATT server. The Flutter
> "Queen" app is a GUI whose buttons map to the writes below (this is the whole
> contract the app drives).

All multi-byte fields are **little-endian**. UUIDs are defined authoritatively in
[`ble_uuids.h`](src/mod/ble_bridge/ble_uuids.h) (base `…-B33F-4BEE-8EE0-…`).

### Command characteristic — `BEE00101` (write)

Layout `{op: u16, a: i32, b: i32}` (a/b optional; min 2 bytes).

Op values `0x0020` (deauth fire) and `0x0040`/`0x0041` (USBEE run/stop) were retired with the
offensive-capability removal; those values are left unused so the wire vocabulary stays stable.

| Op | Value | Extra bytes | Effect | Gate |
|----|-------|-------------|--------|------|
| `CMD_VPET_INTERACT` | `0x0010` | — | Pet the bee (stat bump). Same as VPet Interact char. | — |
| `CMD_NETSCAN_START` | `0x0030` | — | Connect to a target + port scan. Target = the operator's picked network (NetscanTarget char) if set, else the strongest OPEN AP (auto). | `netscan_en` must be on |
| `CMD_NETSCAN_STOP`  | `0x0031` | — | Abort an in-progress scan, disconnect, resume mesh. | — |
| `CMD_CLEAR_APS` | `0x0050` | — | Clear WiFi history (TLV_AP records). | — |
| `CMD_CLEAR_BLE` | `0x0051` | — | Clear BLE history (TLV_BLE records). | — |
| `CMD_SET_NAME` | `0x0060` | `{len:u8, utf8[len≤20]}` | Set/rename this BEE (the swarm-visible operator name). Persists to NVS, becomes the GAP adv name, propagates over gossip (`TLV_NAME`). | owner-only (WRITE_ENC bond) |
| `CMD_RELEASE` | `0x0061` | — | Unbond this BEE: delete the bond, clear owner/name, revert to UNCLAIMED (advertises `BEE-<code>` again). | owner-only (WRITE_ENC bond) |

**Claim / naming.** A BEE is in one of two persisted states. **UNCLAIMED** (factory / after
release): advertises `BEE-<code>` where `code` is a 6-digit number generated once and kept in
NVS; pairing is MITM passkey (`DISPLAY_ONLY`) with `code` injected as the passkey, so the phone
must enter the code shown in the name. The first phone to pair latches as the exclusive **owner**
(matched on its BLE identity address). **CLAIMED**: advertises the operator `name` (e.g. `Buzzby`,
assigned by the app from its wordlist on first bond); reads are `READ_ENC` and control writes are
`WRITE_ENC`, so a non-owner (unencrypted/unbonded) can neither read scan data nor control the BEE,
and on pairing (`ENC_CHANGE`) a non-owner is disconnected + unbonded. (Exclusivity is enforced at
encryption, not by dropping the connection at GAP-connect — that would lock the owner out of
re-pairing after a bond loss.) The owner renames via `CMD_SET_NAME` or reverts via `CMD_RELEASE`. The
code is **not** a strong secret (it is visible in the adv name) — the real barrier is bond
exclusivity / trust-on-first-use. Claim state mirrors to microSD `/claim.bin`; dropping a
`/RELEASE` marker on the card forces UNCLAIMED at the next boot (a local physical-access
recovery, never honored over the air).

### Config characteristic — `BEE00102` (read/write)

Layout `{key: u16, value: i32}` (6 bytes). A write persists to NVS and publishes
`EVT_CONFIG` so live modules react.

| Key | Value | Meaning / values |
|-----|-------|------------------|
| `CFG_HOME_CHANNEL` | 1 | Mesh rendezvous channel (1/6/11) |
| `CFG_POWER_MODE` | 2 | 0=active 1=patrol 2=dormant |
| `CFG_SCAN_INTENSITY` | 3 | 0..3 |
| _(4, 5 retired)_ | 4, 5 | Former deauth test-mode / USB mode keys — retired with the offensive-capability removal; ids left unused |
| `CFG_MAX_RELAY_DEPTH` | 6 | Gossip hop bound (default 3) |
| `CFG_VPET_STATS` | 7 | Packed `forage \| alert<<8 \| bond<<16 \| reson<<24` (byte order unchanged) |
| `CFG_CSI_ENABLED` | 8 | CSI motion tripwire 0/1 (default off) |
| `CFG_PCAP_ENABLED` | 9 | PCAP capture to SD `/pcaps` 0/1 (default off) |
| `CFG_PCAP_CHANNEL` | 10 | Channel pcap dwells on (0 = home channel) |
| `CFG_NETSCAN_ENABLED` | 11 | netscan connect+scan 0/1 (default off) |
| `CFG_NETSCAN_OPEN_ONLY` | 12 | 1 = only auto-connect to OPEN APs (default 1, safety rail) |
| _(13 retired)_ | 13 | Former USBEE arm key — retired with the offensive-capability removal; id left unused |
| `CFG_BEACON_MS` | 14 | Stealth beacon cadence (ms): Lively 5000 / Normal 15000 / Stealth 60000 / Dark 0. Not gated |

**Recon-only build.** The offensive capabilities (deauth transmit and USBEE HID keystroke
injection) have been removed; the device only senses. Their config ids (4, 5, 13) and command
ops (`0x0020`, `0x0040`, `0x0041`) are retired but left unassigned so the wire vocabulary stays
stable. No config key is gated over BLE today; `cfg_key_is_gated()` remains as the hook for any
future gated key.

### Other writable characteristics

| Characteristic | UUID | Write | Effect |
|----------------|------|-------|--------|
| NetscanTarget | `BEE00104` | `{ssid_len:u8, ssid, pass_len:u8, pass}` | Sets the network `netscan` joins (RAM-only, never flashed; empty = clear). Passphrase rides an unauthenticated link today — bonded link is the tracked follow-up. |
| VPet Interact | `BEE00402` | any bytes | Publishes `CMD_VPET_INTERACT` (a tap/pet) |
| ScanControl | `BEE00202` | pagination/ack | Accepted and ignored in MVP (free-running stream) |

### Notify (BEE → phone)

| Characteristic | UUID | Payload |
|----------------|------|---------|
| ScanStream | `BEE00201` | Chunked TLV scan records (`§7.2`: 6-byte header + TLV area). Peer records carry a `TLV_ORIGIN` (0x20) attribution marker + peer MOOD records; local records default to origin 0. Peer operator names ride a `TLV_NAME` (0x21) record: `node_id(u16 LE) name_len(u8) name[name_len≤20]`. **TLV_AP and TLV_BLE now carry trailing age/active fields:** `TLV_AP` ends with `age_s(u16 LE) active(u8)`; `TLV_BLE` ends with `name_len(u8) name[name_len] age_s(u16 LE) active(u8)`. **Forward-compatible:** a decoder that stops at the old length defaults `age_s=0, active=1, name=∅`. **Encoder sentinel:** `now_ms==0` encodes `age_s=0, active=1` (gossip uses this; phone-link passes real clock). |
| Status | `BEE00103` | `{mode:u8, channel:u8}` |
| NetscanStatus | `BEE00105` | `{state:u8, reason:u8, hosts:u16, ports:u16, ip[4], ssid_len:u8, ssid}` — netscan run progress/outcome (connecting→scanning→done/failed) so the phone can show whether a scan joined and what it found |
| Metrics | `BEE00302` | `{uptime_s:u32, free_heap:u32, bus_drops:u32}` |
| Battery | `0x2A19` | Level 0..100 (placeholder until power module) |
| VPet Stats | `BEE00401` | `{mood, forage, alertness, bond, resonance, stasis}` (6 B, this BEE / origin 0) |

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
