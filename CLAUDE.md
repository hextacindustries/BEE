# PROJECT BEE — Hexagonal Pentesting Badge Swarm

## Vision
A modular, open-source security/recon tool disguised as a gamified "bee waifu" vpet that runs on the Seeed Studio Xiao ESP32 S3. Multiple BEEs form a cooperative swarm via ESP-NOW mesh, sharing threat intel and network discoveries through a gossip protocol. A mobile app connects via BLE and acts as the "Queen Bee" aggregator. An optional LoRa module extends range. Launching grassroots at DEFCON 2026 (early August; ~2–3 weeks out as of this writing), sold/handed out to create a live swarm proof-of-concept.

## Build Status (2026-07-20)
All MVP firmware modules are implemented and registered; the Queen app has a working BLE client. Remaining work before DEFCON is polish, on-hardware swarm validation, and the app UI.

**Firmware (`firmware/src/`)** — all 10 modules registered in `core/registry.cpp`:
- Core runtime: Event Bus, modal Radio Manager, promiscuous RX pump, NVS config store, module registry
- `wifi_enum` (AP/STA discovery) · `ble_scan` (BLE discovery) · `csi` (motion tripwire) · `pcap` (promiscuous → USB-C) · `netscan` (STA-connect + nmap-like port scan) · `deauth` (PoC, order-only + app-confirmed) · `usbee` (DuckyScript HID; real HID in the IDF fork when `usb.mode`=hid, else audited dry-run) · `gossip` (ESP-NOW mesh, AES-128-GCM sealed) · `vpet` (personality/mood) · `ble_bridge` (NimBLE GATT peripheral, Queen link)
- BLE link is **encrypted + bonded** (LE Secure Connections, Just Works); control writes require an encrypted link; restricted config keys are refused over BLE.
- Per-unit identity: each BEE self-names `BEE-XXXXXX`; the phone can rename its view locally.

**Mobile app (`mobile-app/`, Flutter)** — scaffold + protocol layer + BLE client done:
- `flutter_blue_plus` (pinned `^1.36.8` — do NOT bump to 2.x, license), `ChangeNotifier` global `bee` state
- Protocol mirror of the firmware wire format (`protocol/tlv.dart`, `wire.dart`, `chunk.dart`, `gatt.dart`) with protocol-parity tests
- Connects, streams scan results, drives the control surface; the rich VPET/Swarm UI is the current work-in-progress.

**Not yet:** on-hardware multi-BEE swarm validation, the redesigned app UI (HIVE screen, Queen-centric layout), OTA, LoRa hardware bring-up, 3D case finalization.

## Hardware
- **Primary:** Seeed Studio Xiao ESP32 S3 (8MB PSRAM, 8MB Flash, dual-core, USB-C, onboard battery charging pads)
- **Optional:** WIO SX1262 LoRa module (pops on, no soldering; graceful degradation if absent)
- **Power:** LiPo battery soldered to Xiao pads; a few hours continuous scan, longer in power-save mode
- **Form Factor:** 3D-printed hexagonal case, keychain/lanyard badge style (~50 units for DEFCON)
- **Charging:** USB-C native

## Core MVP (Launch at DEFCON)
Must ship day one (all implemented in firmware; see Build Status):
1. **WiFi enumeration** — SSID discovery, MAC collection, RSSI mapping, channel analysis
2. **Network connection + nmap-like scanning** — auto-connect to open networks (optional/toggleable, OPEN-only safety rail), full port enumeration + quick alive scans
3. **Deauthentication frames** — proof-of-concept; order-only (explicit target, app-confirmed), bounded + rate-limited + audited
4. **BLE scanning** — device discovery and advertisement sniffing
5. **Packet capture (PCAP)** — promiscuous capture written as binary libpcap to microSD (`/pcaps/*.pcap`, opens in Wireshark; keeps bulk captures off the 8MB flash)
6. **CSI motion detection** — passive WiFi tripwire using AP beacon signals, real-time alerts, toggleable
7. **Gossip mesh** (ESP-NOW) — distributed intelligence sharing:
   - Scan data (SSIDs, MACs, RSSI)
   - Threat intel (anomalies, deauth patterns)
   - Network fingerprints (rogue AP heuristics)
   - VPet personality/mood info
8. **Lightweight encrypted messaging** — Meshtastic-style routable encryption, QR code friend pairing for identity
9. **VPet system** — 4 stats max (Forage, Alertness, Bond, Resonance), each 1:1 with a real telemetry driver, **no permadeath** (stasis/amber mechanics: dormant BEEs gain no experience but never fail)
10. **Mobile app (BLE)** — Queen Bee aggregator, real-time scan display, network graph viz, RSSI heatmaps, swarm status, control panel (start/stop scans, channel hopping, intensity), battery indicator, vpet interaction

## Optional v1.0 (ship if ready; not launch-blocking)
- **USBEE / HID keystroke automation** — DuckyScript keystroke injection via the Xiao's native USB-OTG (no external ATmega, unlike Marauder 7), an established pentest technique for automating a host you own or are engaged to test. USB is a modal resource: CDC-ACM (PCAP/console) ↔ HID (USBEE) are mutually exclusive, selected by the `usb.mode` NVS flag — **switchable from the app** (a write reboots the BEE to re-enumerate). RUN is an explicit, app-confirmed order that runs only operator-loaded scripts against the host it's plugged into; it really types only in Ducky (hid) mode, else it's an audited dry-run. DuckyScript payloads load from the SD card (`/scripts`), falling back to a compiled-in default. The **pure-IDF build (`firmware-idf/`)** is now the only build: real HID and full recon coexist in one image. The legacy dual `arduino,espidf` `firmware/` build (which could only dry-run HID — a two-TinyUSB collision) was **retired 2026-07-21**. See ARCHITECTURE.md §2.13.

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
- Seamless USB CDC↔HID modal switching (MVP switches via reboot/re-enumeration)
- HelTec WiFi LoRa V3/4 board support

## Architecture Principles
- **Modular firmware:** Each feature is a self-contained module registered by one line in `core/registry.cpp`; clean interfaces; no hard dependencies. Modules never call each other — they communicate only via fixed-size POD events on the Event Bus or via shared core services.
- **Radio ownership:** The modal Radio Manager is the sole owner of `esp_wifi_set_mode/channel/promiscuous` and raw TX; modules lease the radio, never touch it directly.
- **Graceful degradation:** LoRa optional, features toggle on/off without breaking the core loop; an empty module table still boots.
- **Open-source from day one:** Public repo, encourage community forks/customization.
- **Extensible protocol:** ONE TLV vocabulary (`proto/tlv.*`) is shared by gossip and BLE ScanStream; the firmware serializer is byte-for-byte authoritative and the app mirrors it. Gossip format supports future payloads (new threat types, stats, etc.).
- **Low power design:** Power-save mode with periodic ESP-NOW beaconing for mesh participation.
- **USB-C first:** PCAP streaming, firmware flashing, config updates all via USB-C.

## Development Constraints
- **Solo developer** (user is solo).
- **DEFCON 2026 deadline** (early August; ~2–3 weeks out as of 2026-07-20).
- **Manual flashing:** Each of ~50 units flashed via USB-C (not a bottleneck).
- **8MB flash constraint:** Use LittleFS for logs, stream PCAPs to phone.
- **BLE MTU limits:** Scan results ship in chunked TLV batches; pagination/compression as needed.
- **Dense RF environment:** DEFCON has high WiFi traffic; adaptive channel selection helps.
- **Ethical/legal:** Passive or user-consented active scanning; deauth/USBEE fire only on explicit, app-confirmed operator orders (the operator is the safety) and stay bounded/audited; Goons monitoring the venue.

## Firmware Build (Windows)
- **Single build: the pure-ESP-IDF fork in `firmware-idf/`** (`framework = espidf`, env `xiao_esp32s3_idf`). The legacy dual `arduino, espidf` `firmware/` build was **retired 2026-07-21**; `firmware/src/` remains as the shared source tree the fork compiles directly (core/, proto/, and the trivial modules) — do not delete it.
- ESP-IDF rejects spaces in the project path, and the repo lives under `...\PROJECT BEE\`. A persistent junction `C:\bee` points at the repo root; **build through it from PowerShell** — Git Bash resolves the junction back to the spaced path and fails.
  - `Set-Location C:\bee\firmware-idf; & 'C:\Users\shext\.platformio\penv\Scripts\pio.exe' run`
  - `pio run --target upload` to flash; `pio device monitor` for serial (115200, output-only).
- After editing `sdkconfig.defaults`, delete `sdkconfig.xiao_esp32s3_idf` before rebuilding so new defaults take effect. Deleting/renaming a globbed shared source needs `pio run -t fullclean` to re-glob.

## Game/Tool Ratio
**30% gamification / 70% security tool** — it's a hacker dressed as a bee waifu, not the other way around.

## VPet System Detail
- **No permadeath:** BEEs enter stasis ("encased in amber") if neglected for extended periods.
- **Stasis behavior:** No stat gains, no activity, no guilt; can "break out" anytime.
- **Stats (4 max, each 1:1 with a real driver so the app shows them honestly).** Wire byte layout is `{mood, forage, alertness, bond, resonance, stasis}` (6 B):
  - **Forage** — ordinary discoveries (novel AP/STA/BLE/port); the whimsical "finding nectar" stat.
  - **Alertness** — danger sense: anomalies, rogue APs, CSI motion, deauth (the vigilance stat).
  - **Bond** — operator care (petting), **anti-farmed** (diminishing returns keyed on time-since-last-care + per-window cap, so mashing a pet button yields ~0; rewards consistent attention).
  - **Resonance** — swarm influence (gossip propagation speed, mood contagion across BEEs).
- **Stat gains:** Active scanning (Forage), threat detections (Alertness), operator care (Bond), swarm proximity + mood contagion (Resonance).
- **Honest mood:** flavour follows the dominant recent driver (discovery→CURIOUS, danger→ALERT/AGITATED/FIERCE by an internal short-term arousal pulse, else CALM; stasis→DORMANT) — never `avg(stats)`. Mood enum: `DORMANT, CALM, CURIOUS, ALERT, AGITATED, FIERCE`. The app shows the mood + a one-line "why."
- **Queen = the phone, honest:** the phone's mood ring shows the connected BEE's real vpet; swarm peers appear attributed (via `TLV_ORIGIN` = 0x20 on the BLE ScanStream) in Swarm Intel, not blended into a fake aggregate.
- **Stealth Mode:** beacon cadence is tunable via the non-gated `CFG_BEACON_MS` config key with named presets — Lively (5 s) / Normal (15 s) / Stealth (60 s) / Dark (0 = mesh-silent: originates no beacon, still listens; local vpet + phone GATT unaffected).
- **Mood infection:** a BEE's mood influences nearby swarm members via gossip.

## Wire Contract & Security Invariants (do not weaken)
- **Firmware is authoritative** for every byte layout; the app mirrors it. TLV records: `type(1) len(1) value(len)`, little-endian. `TLV_ORIGIN` (0x20) carries a `u16 origin_id` marking which BEE saw the records that follow (local = origin 0, no marker needed).
- **Operator-armed active-test model (the operator is the safety):** the active/transmitting modules (`deauth`, `usbee`) — the ones that emit RF or keystrokes rather than just listen — fire only on an **explicit, targeted `FIRE`/`RUN` order** against in-scope infrastructure the operator owns or is engaged to test; they never auto-fire and never pick a target themselves. The Queen app **warns and confirms** before sending each order; an experienced operator can disable that nag with the phone-local *"skip fire confirmations"* toggle (STINGER screen). Firmware keeps the honest engineering rails that are NOT ethics-theater — **do not remove them:** deauth's bounded burst (≤8 frames) + rate-limit + audit WARN per burst; usbee only *really types* when the BEE is in Ducky (hid) USB mode (else it's an audited dry-run). There is **no separate arm flag and no physical BOOT-button gate** — `mod/armgate` was retired, and `CFG_DEAUTH_TEST_MODE`/`CFG_USBEE_ARMED` remain in the config enum only for wire-key stability (unused by logic).
- **`CFG_USB_MODE` is a modal PORT SELECTOR, not a fire control — it IS settable over BLE:** it picks the USB personality (`0`=cdc console/PCAP, `1`=hid Ducky). `cfg_key_is_gated()` refuses only `CFG_DEAUTH_TEST_MODE` and `CFG_USBEE_ARMED` (kept off BLE as a courtesy; they gate nothing now). Because USB is modal and latches at boot, a `usb.mode` write persists to NVS and **reboots** to re-enumerate; the bonded phone reconnects in the new mode. Status characteristic **byte 2** is now capability/mode flags (READ-ONLY): bit0 deauth present, bit1 Ducky-mode-live (a RUN will really type). *Rationale: the 3D case is a sealed hex keychain with no accessible BOOT button; the operator (a certified pentester) drives mode + firing from the app, with the confirm dialog as the trigger-finger safety.*
- **WiFi credentials are RAM-only**, never flashed to NVS. The assistant must never enter or commit the user's real WiFi password; bench-test creds live only in temporary uncommitted blocks, stripped before commit.
- **Gossip:** dedup by `(origin, seq)`; timestamp + origin tracking to avoid loops; novelty-only sharing to reduce chatter; configurable relay hop bound (`CFG_MAX_RELAY_DEPTH`, default 3).

## BLE Pairing / Identity
- **Today:** LE Secure Connections + Just Works bonding encrypts and bonds the phone↔BEE link. Each BEE self-assigns a `BEE-XXXXXX` name; the phone stores a local rename.
- **Planned:** QR-code friend pairing for cross-BEE swarm identity (CLAUDE.md MVP #8), so encrypted messaging can route without manual key entry.

## DEFCON Deployment Model
- **Grassroots distribution:** ~50 units handed out/sold from a backpack.
- **Live swarm proof-of-concept:** Everyone's Queen phone gets "JUICED" with collective intelligence.
- **Raid boss encounter:** Optional Wasp Queen node with an HP pool the swarm attacks together.
- **Media/hype:** Live word-of-mouth + social media; no pre-con campaign required (just ship a great product).
- **Self-imposed limits:** Respect Goons monitoring; operate in designated demo areas if needed.

## Post-DEFCON Plans
- Release all firmware + app code open-source.
- Supply raid boss firmware for community fun.
- Accept community contributions & forks.
- Support customer-built personal swarms.

## Key Technical Notes
- **CSI implementation:** Passive listening to AP beacons for tripwire detection (opt-in, default off).
- **Encryption:** Lightweight (not TLS); authenticated AES-128-GCM sealing that fits the ESP-NOW MTU (~250 bytes); Reticulum-inspired approach.
- **Gossip protocol:** Timestamp + origin tracking to avoid loops; novelty-only sharing; configurable relay logic for mesh scaling.
- **Power model:** Continuous scanning ~2–4 hours; power-save mode extends runtime with periodic beaconing.
- **LoRa optional:** Firmware detects the module on boot; LoRa-equipped BEEs act as relay hubs for gossip across large venues.

## Success Metrics
- At DEFCON: Minimum 3–5 BEEs in active swarm, live gossip/coordination demonstrated.
- Post-DEFCON: Positive community feedback, forks/customizations, repeat customers building personal swarms.

---

*Last updated: 2026-07-20. Built incrementally; features ship as ready.*
