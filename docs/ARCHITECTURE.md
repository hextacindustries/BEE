# PROJECT BEE — Firmware & System Architecture

*Status: v1.0 (MVP / DEFCON launch). Role: systems architect. Target: Seeed Xiao
ESP32-S3 + optional WIO SX1262. Supersedes the earlier high-level sketch; see §11 for
the two decisions this revises in [`PROTOCOL.md`](PROTOCOL.md).*

This is the actual architecture — component boundaries, interfaces, data flows, and the
reasoning behind each call. It is written to be built by one person in four weeks.
Wherever cleanly-abstracted and shippable-fast conflict, it picks shippable and says so.

## 0. The two load-bearing ideas

Everything below rests on two decisions. Read these first; the rest is detail.

**A. One shared radio, arbitrated by a Radio Manager.** WiFi (2.4 GHz) and BLE share a
single physical radio. Almost every MVP module wants that radio in a *mutually
exclusive* mode: promiscuous sniffing (PCAP, CSI, WiFi enum), STA-connected (active
port scan, CSI off an associated AP), raw TX (deauth), a fixed channel (ESP-NOW mesh),
or coexistence time-slices (BLE). These cannot all run at once. If modules touch
`esp_wifi_*` directly they will fight and the core loop will crash. So a **Radio
Manager** owns radio mode and channel and hands out time. This is not elegance — it is
the difference between shipping and not. It is the highest-risk component (§8.1).

**B. Modules never call each other — they publish to an Event Bus.** Loose coupling is
a hard requirement ("each can be ripped out without breaking the core loop"). We get it
by forbidding direct inter-module calls. A module publishes typed events to a central
pub/sub bus and subscribes to what it needs. Delete a module and it simply stops
publishing; no consumer has a compile- or run-time dependency on it. The BLE bridge,
the gossip engine, and the vpet all consume the same observation stream without knowing
who produced it.

Everything else — the module map, the data flows, the budgets — is the consequence of
these two choices.

---

## 1. Core runtime (the part no module may remove)

The core loop that must never crash is small and boring on purpose: four components
plus the FreeRTOS scheduler. If every feature module is stripped out, this still boots,
blinks, beacons on the mesh, and talks to the phone.

### 1.1 Event Bus (`core/bus`)
- **What:** in-process publish/subscribe over FreeRTOS queues.
- **Interface:**
  - `bus_publish(topic, const evt_t* e)` — copies a fixed-size event into subscriber
    queues. Non-blocking; if a subscriber queue is full it drops (with a counter) and
    never blocks the publisher.
  - `bus_subscribe(topic_mask) -> QueueHandle_t` — a queue the module drains on its own task.
- **Contract:** events are **plain-old-data, fixed max size** (`evt_t`, §2.1). No
  pointers to caller-owned memory cross the bus except PSRAM-backed, ref-counted **blob
  handles** used only for bulk payloads (PCAP frames, raw CSI) — never for small records.
- **Why copy, not zero-copy:** zero-copy needs shared ownership and lifetime rules that
  eat days of debugging. Copying a ≤64-byte event is free. Shippable beats clever.

### 1.2 Radio Manager (`core/radio`)
- **What:** sole owner of `esp_wifi_set_mode`, `esp_wifi_set_channel`, promiscuous
  enable, and raw TX. Runs a **superframe scheduler**: a repeating cycle divided into
  slices, each slice granting one radio mode to one requester.
- **Interface (modules request, never command):**
  - `radio_request(mode, channel, min_dwell_ms, priority) -> lease_id`
  - `radio_release(lease_id)`
  - `radio_on_slice(cb)` — fired at the start of each slice the module owns: "you have
    the radio on channel N for D ms, go."
  - `radio_current() -> {mode, channel}` — read-only (ESP-NOW TX must match current channel).
- **Superframe (default 1000 ms, tunable):**
  ```
  Normal: |<-- MESH -->|<---- SNIFF/SCAN ---->|<-- MESH -->|<---- BLE coexist ---->|
              home ch        hop or dwell         home ch      (continuous, throttled
              ESP-NOW        (promisc / RAWTX)    ESP-NOW       during WiFi-TX-heavy
              TX+RX          one active consumer  TX+RX         slices via backpressure)

  STA active (netscan): |<---- STA SCAN --->|<---- STA SCAN --->| ... (looped until release)
                           AP channel          AP channel
                           (mesh rendezvous SUSPENDED; node leaves swarm temporarily)
  ```
  - **Mesh rendezvous windows** pin the radio to the swarm's *home channel* (1/6/11) so
    all BEEs hear each other's ESP-NOW. Without this, channel-hopping scans silently
    break the mesh (risk §8.2). **Exception: STA (connected scans) suspend the mesh
    entirely** while active (§2.3), because the WiFi stack locks the radio to the AP's
    channel and leaving it drops the association.
  - **Sniff/scan slices** belong to whichever WiFi-consuming module is active — **only
    one at a time**, enforced by the scheduler. CSI/PCAP dwell; WiFi-enum hops;
    RAWTX (deauth) is high-priority.
  - **BLE** is not a slice; it runs through the ESP32-S3 coexistence layer continuously,
    but the Radio Manager throttles WiFi TX while a BLE bulk transfer is in flight
    (backpressure from `ble_bridge`).
- **Degradation:** if a mode is unavailable (two modules want promiscuous), the
  lower-priority requester simply isn't granted a slice this cycle. No error; it waits.
- **Shippable call:** the superframe is **modal and coarse**, not a fine real-time
  scheduler. Two WiFi sniffing modes never run concurrently — the app picks one active
  WiFi consumer. We ship documented modal exclusivity, not flaky pretend-concurrency.

### 1.3 Module lifecycle & registry (`core/module`)
Every feature module implements one vtable, so the core drives them uniformly and
removal is a one-line registry edit:
```c
typedef struct {
  const char* name;
  uint32_t    caps;                 // RADIO_WIFI | RADIO_BLE | USES_PSRAM | USES_USB | NEEDS_LORA ...
  bool  (*init)(void);              // allocate, subscribe; return false to disable cleanly
  void  (*start)(void);             // begin work (may radio_request)
  void  (*stop)(void);              // release radio, stop producing; crash-safe, idempotent
  void  (*tick)(uint32_t now_ms);   // optional periodic hook on Core 1
  cJSON*(*status)(void);            // optional introspection for BLE/telemetry
} bee_module_t;
```
- **Contract:** `init()` returning `false` (LoRa absent, PSRAM alloc failed) removes the
  module from the active set with zero effect on others. `stop()` always leaves the
  radio released. Modules live in a static registry array; deleting a feature = deleting
  its file and one array entry.

### 1.4 Config & persistence (`core/config`)
- Wraps NVS (toggles, counters, and small packed state — e.g. the 4 vpet stats as one u32)
  and LittleFS (larger blobs: identity keys, fingerprint cache, log — §3.2).
- `config_get/set(key)`; changes publish `EVT_CONFIG` so live modules react (toggle
  deauth test-mode, change home channel, scan intensity).

### 1.5 Task/core layout
FreeRTOS, pinned deliberately. **Core 0 (PRO_CPU)** hosts the ESP-IDF WiFi/BT stack and
its interrupts — kept for radio-time-critical work only. **Core 1 (APP_CPU)** runs all
application logic.

| Task | Core | Prio | Role |
|---|---|---|---|
| WiFi/BT stack (IDF) | 0 | high | radio driver, promiscuous RX callbacks (ISR-like) |
| `radio_mgr` | 0 | high | superframe timing, mode/channel switching |
| `rx_pump` | 0 | high | drains raw-frame ring → minimal parse → `bus_publish` |
| `espnow_io` | 0 | med | ESP-NOW TX/RX during mesh windows |
| `bus_dispatch` | 1 | med | fan-out to subscriber queues |
| `gossip` | 1 | med | dedup, relay, TTL, mood merge |
| `vpet` | 1 | low | stat integration, mood, stasis |
| `ble_bridge` | 1 | med | GATT server, chunking, backpressure |
| `pcap` | 1 | med | drains capture ring → `/pcaps/*.pcap` on SD |
| `usbee` | 1 | med | DuckyScript parse → USB HID reports (HID mode only) |
| feature modules | 1 | low–med | scan orchestration, CSI DSP, BLE-scan |

**The hard rule for Core 0:** promiscuous/ESP-NOW RX callbacks run high-priority,
near-ISR. They must **only copy the frame into a lock-free ring and return**. All
parsing, dedup, serialization, and math happen on Core 1. Blocking or heavy work in an
RX callback drops frames and destabilizes the WiFi stack. This is the top firmware
footgun and the reason for the `rx_pump` indirection.

---

## 2. Module map

Per module: **inputs → outputs**, **interface contract** (how it plugs into bus/radio
so it's swappable), **core**.

### 2.1 The one canonical record: `bee_observation_t`
All sensing modules emit the *same* type. This is what lets one pipeline serve BLE,
gossip, and vpet with no per-module glue.
```c
typedef enum { OBS_WIFI_AP, OBS_WIFI_STA, OBS_BLE_DEV, OBS_PORT,
               OBS_CSI_EVENT, OBS_ANOMALY } obs_kind_t;

typedef struct {                 // <= 48 bytes, fits in evt_t
  obs_kind_t kind;
  uint8_t    mac[6];             // AP/STA/BLE addr (or target for PORT)
  int8_t     rssi;
  uint8_t    channel;
  uint32_t   ts_ms;              // local monotonic
  uint16_t   flags;             // enc type, hidden, is_rogue_suspect, ...
  union {
    struct { char ssid[33]; }                 wifi_ap;
    struct { uint16_t port; uint8_t proto; }  port;
    struct { uint16_t appearance; }           ble;
    struct { int16_t doppler_cq; }            csi;   // compact CSI-derived metric
  };
} bee_observation_t;
```
`evt_t` is a tagged wrapper (topic + `bee_observation_t`, or a small control struct, or
a PSRAM blob handle). Bulk data (raw PCAP frames, full CSI matrices) never travels as a
value event — it goes to a PSRAM ring and only a *handle* is published.

### 2.2 WiFi Enumeration (`mod/wifi_enum`)
- **In:** promiscuous mgmt frames from `rx_pump` (beacon/probe **and** deauth/disassoc);
  scan-intensity config.
- **Out:** `EVT_OBSERVATION{OBS_WIFI_AP|OBS_WIFI_STA}`; `EVT_OBSERVATION{OBS_ANOMALY}` when a
  deauth/disassoc **flood** or a **rogue device** (pwnagotchi / Pineapple / KARMA multi-SSID)
  is seen (all rate-limited).
- **Contract:** requests `RADIO_WIFI` promiscuous with **hop** dwell; keeps an AP/STA
  table in PSRAM (dedup by MAC, update RSSI/last-seen); publishes only *novel or
  changed* entries (rate-limited). Removing it just stops AP observations.
- **Deauth-flood detector:** the same drain also counts deauth (fc `0xC0`) + disassoc
  (`0xA0`) frames in a 1 s sliding window; ≥6/window trips an `OBS_ANOMALY` carrying the
  fingerprint (channel, RSSI, subtype, and **distinct spoofed transmitter-MAC count** —
  1≈targeted, many≈carpet spoof). It rides here, not in a standalone module, because
  `rx_pump` allows exactly one modal consumer of the frame ring and this module is it.
  That anomaly drives vpet Alertness, ships to the phone as a ⚠️ alert (Alerts dashboard),
  and gossips to the swarm. Distinct from §2.4, which is about *transmitting* deauth.
- **Rogue-device sniffers:** the same beacon drain also flags other pentest gear nearby, each
  a rate-limited `OBS_ANOMALY` with a distinct subtype (deduped per device, one alert/minute):
  - **Pwnagotchi** (`ANOM_PWNAGOTCHI`) — beacon source MAC `de:ad:be:ef:de:ad`, the fixed
    signature every pwnagotchi advertises. Hard, reliable.
  - **Pineapple** (`ANOM_PINEAPPLE`) — beacon source OUI in a small suspicious-vendor list.
    Trivially spoofed and a real Pineapple often clones a target OUI, so it's a *hint* only
    (the app labels it "OUI hint"); the behavioural catch below is the strong tell.
  - **Multi-SSID / KARMA** (`ANOM_MULTISSID`) — one BSSID advertising ≥5 distinct SSIDs
    (tracked in a bounded SRAM table). A legit multi-SSID AP uses a different BSSID per SSID,
    so same-BSSID-many-SSIDs is Evil-Twin/KARMA behaviour. Distinct-SSID count rides in `flags`.
- **Core:** parse on `rx_pump` (0); table + publish on 1.

### 2.3 Active Connect + Port/Alive Scan (`mod/netscan`)
- **In:** operator-picked target (`NetscanTarget` char → RAM-only `core/netscan_target`,
  preferred) or open-network auto-connect toggle (fallback); a **scan profile** in the
  `CMD_NETSCAN_START` `a` operand (`0`=full common-port scan, `-1`=ping/host-discovery,
  `-2`=ARP/L2 host-discovery, `>0`=single TCP-port sweep of that port — the app's HTTP/SSH/RDP/…
  presets). Absent/old app ⇒ `0` ⇒ full scan.
- **Out:** `EVT_OBSERVATION{OBS_PORT}` (one per open port; **port 0 = a ping/ARP "host
  alive" marker**, no specific port); `EVT_STATUS{netscan_status_t}` on `TOPIC_STATUS`
  at each run transition (connecting → scanning → done/failed, with hosts/ports/ip),
  which `ble_bridge` forwards to the phone as `NetscanStatus` (`BEE00105`).
- **Contract:** requests `RADIO_WIFI` **STA-connected** (exclusive — cannot co-run with
  promiscuous sniffers; scheduler enforces). lwIP sockets for TCP-connect scans +
  ICMP/ARP alive sweeps. Async, bounded concurrency to cap RAM. Auto-connect to open
  APs is **off by default**, config-gated, consent-logged.
- **ARP profile (`-2`):** real layer-2 discovery — finds hosts that answer ARP but drop TCP
  (silent/firewalled). lwIP's ARP table is 10 entries and this build has TCPIP core-locking
  **off**, so `etharp_*` is touched only from the tcpip thread via `esp_netif_tcpip_exec`, in
  table-sized batches (request → 250 ms settle → read stable entries → repeat). The host MAC is
  logged to serial; shipping host+MAC/vendor to the phone is a tracked follow-up.
- **Coexistence rule:** STA locks the radio to the AP's channel; the Radio Manager
  **suspends mesh rendezvous windows** while the STA lease is held (node briefly leaves
  swarm, scan monopolizes radio for bounded time ≤45s). Resume on scan completion or abort.
- **Safety rail:** `CFG_NETSCAN_OPEN_ONLY` (default 1) constrains the **auto**-target to
  unencrypted APs only; a bench override is commented out for dev testing. An explicit
  operator-picked target (with its key) is a deliberate choice and bypasses this rail.
- **Core:** 1, radio via manager (priority 11).
- **Shippable call:** "nmap-like" = TCP-connect + top-N ports + ARP alive sweep. No
  SYN-stealth or OS fingerprinting in MVP (v1.1).

### 2.4 Deauth TX (`mod/deauth`)
- **In:** `CMD_DEAUTH_FIRE` command from ble_bridge (explicit target BSSID/client/channel),
  **test-mode gate** (hard flag + per-session confirm via `CFG_DEAUTH_TEST_MODE`).
- **Out:** TX status counters; `EVT_OBSERVATION{OBS_ANOMALY}` when observing others' deauth.
- **Contract:** requests a short high-priority `RADIO_WIFI_RAWTX` slice (priority 13). Never
  auto-targets; target must arrive explicitly as a `CMD_DEAUTH_FIRE` order. **Order-only:**
  fires on the explicit, targeted command (the Queen app warns + confirms before sending it);
  there is no separate arm flag. Honest rails remain: rate-limited (500 ms between orders),
  bounded burst (max 8 frames/order), self-logs every fire (WARN audit line: target, count, TX
  result). Absent module = feature gone.
- **Technical:** The ESP-IDF WiFi stack's `ieee80211_raw_frame_sanity_check` blocks spoofed
  source MACs by default; the module overrides it to allow frame injection, paired with the
  linker flag `-Wl,--allow-multiple-definition` in `platformio.ini` (entry order places the
  override before the libc archive). Promiscuous mode is auto-enabled for `RADIO_WIFI_RAWTX`
  by `radio.cpp::apply()` to support raw-frame emission.
- **Core:** 0 for TX timing (burst transmitted in slice callback, ISR-like), orchestration
  on 1 (gating, command handling).
- **Ethics/legal:** never auto-targets; fires only on an explicit, app-confirmed operator
  order against in-scope infrastructure — a bounded diagnostic/PoC control, not a broadcast
  disruptor, per project intent (Goons monitor the venue).

#### 2.4.1 Arm model (operator-armed; `mod/armgate` **retired**)
The active/transmitting modules are **operator-armed: the operator is the safety.** `deauth`/`usbee`
fire only on an explicit, targeted `FIRE`/`RUN` order against infrastructure the operator owns or is
engaged to test, and the Queen app **warns + confirms** before sending each one (an experienced operator can disable the confirm via a phone-local *"skip fire
confirmations"* toggle on the STINGER screen). There is no separate arm flag and **no physical
BOOT-button gate** — `mod/armgate` was removed. `CFG_DEAUTH_TEST_MODE`/`CFG_USBEE_ARMED` remain
in the `config_key_t` enum only for wire-key stability (nothing reads them). *Rationale:* the 3D
case is a sealed hex keychain with no accessible BOOT button; a certified-pentester operator
drives mode + firing from the app, with the confirm dialog as the trigger-finger safety.
`ble_bridge` Status characteristic **byte 2** is now capability/mode flags (READ-ONLY): bit0
deauth present, bit1 Ducky-(hid)-mode-live (a usbee RUN will really type). `cfg_key_is_gated()`
still refuses `CFG_DEAUTH_TEST_MODE`/`CFG_USBEE_ARMED` over BLE as a courtesy, but **`CFG_USB_MODE`
is now BLE-settable** — it's a modal port selector, not a fire control (§2.13).

### 2.5 BLE Scanning (`mod/ble_scan`)
- **In:** scan enable/interval.
- **Out:** `EVT_OBSERVATION{OBS_BLE_DEV}` + small ad payload inline; `EVT_OBSERVATION{OBS_ANOMALY}`
  (ANOM_BLE_* subtypes) when a tracker/rogue-device sniffer matches.
- **Contract:** BLE controller in **observer** role (passive, no scan requests). Coexists
  with WiFi via the coexistence layer; holds no radio lease (runs through BLE coexistence
  layer). Removable with no effect.
- **Tracker/rogue sniffers:** each advertisement is classified (own per-device dedup, one alert
  /min) and notable devices raise an `OBS_ANOMALY` that lands in the phone's Alerts dashboard and
  drives Alertness — same path as the WiFi sniffers (§2.2). All **passive** (read-only; no spam):
  - **AirTag / Find My** — Apple mfg `0x004C` with offline-finding type `0x12` (AirTag-class).
  - **Flipper Zero** — Flipper mfg `0x0FBA`, or service UUID `0x3081/0x3082/0x3083`.
  - **Card skimmer** — advertised name `HC-03 / HC-05 / HC-06` (BT-serial skimmer modules).
  - **Flock camera** — XUNTONG mfg OUI `0x09C8` + a `TN`-prefixed serial (Flock Safety ALPR).
- **Core:** 1.
- **Critical ordering:** `ble_scan` **must start after `ble_bridge`** in the module registry.
  If `ble_scan::init()` calls `NimBLEDevice::init()` before `ble_bridge` has registered
  the GATT server, `ble_gatts_start()` aborts and the BEE fails to boot. The implementation
  is defensive (`if (!NimBLEDevice::getInitialized())`), but the registry enforces the
  order for safety.
- **Note:** `ble_scan` (observer) and `ble_bridge` (GATT peripheral) share one BLE
  controller; both live behind one BLE subsystem lock that arbitrates scan vs advertise/connect.

### 2.6 PCAP Capture → microSD (`mod/pcap`)
- **In:** promiscuous frames (shares the `rx_pump` feed), snaplen + filter config.
- **Out:** a binary libpcap file per capture at `/pcaps/beeNNNN.pcap` on the SD card
  (via `core/storage`) — not the bus, not internal flash. Opens directly in Wireshark.
- **Contract:** requests `RADIO_WIFI` promiscuous **dwell** (exclusive WiFi consumer).
  Frames land in a PSRAM ring; the drain task writes records to the open `.pcap`. **Applies
  snaplen truncation + prefilter** before enqueue to survive throughput limits. No card ⇒
  silent no-op sink (status `"sd":false`); if the ring overflows → drop with counter, never
  block RX.
- **Core:** copy on 0, drain on 1.
- **Shippable call:** truncated/filtered capture, not wire-speed. Full-rate capture will
  overflow the ring in a dense room (§8.5); we cap it and say so.
- **USB-independent:** capture no longer touches USB — the legacy `PCAP:<b64>`-over-CDC
  stream was retired 2026-07-21 once SD became the sink, so `pcap` runs unchanged in either
  USB mode (console *or* `usbee` HID, §2.13). SD is the sink; USB is free for HID.

### 2.7 CSI Motion Detection (`mod/csi`)
- **In:** CSI records from the driver (`esp_wifi_set_csi`), off overheard beacons in
  promiscuous mode. Per-source (per-MAC) baselines, so no single locked reference AP is
  required.
- **Out:** `EVT_OBSERVATION{OBS_CSI_EVENT}` tripwire alerts (compact metric — the ratio
  score ×100 in `obs.csi.doppler_cq` — not the raw matrix).
- **Contract:** CSI is a **passenger, never a driver.** It enables `esp_wifi_set_csi` and
  rides whatever promiscuous window is already open — in practice `wifi_enum`'s hopping
  windows, which is where packets (hence CSI) actually flow across the channels where APs
  live. It also parks a **priority-1** home-channel promiscuous fallback lease that only
  wins when no real consumer wants WiFi (lone-BEE self-sufficiency), so it never starves
  the scanner. Detection is a per-subcarrier amplitude temporal-delta with an EWMA baseline
  and a ratio score `motion/(mu+1)`; a static room asymptotes just under 1.0 and real motion
  clears the 1.2 trip gate. Core-0 copy-only CSI callback; DSP on Core 1. Opt-in
  (`CFG_CSI_ENABLED`, default off). Raw CSI never leaves the device.
- **Core:** 0 (copy-only tap), 1 (DSP).
- **Design note (as-built):** an earlier "CSI lock" — a *dominant* high-priority
  home-channel lease meant to force dense same-channel sampling — was tried and **reverted**:
  it out-ranked `wifi_enum` in the scheduler and starved it onto the barren ESP-NOW home
  channel, delivering `rx=0`. The coarse hop cadence turns out to be sufficient for the
  delta metric to trip on a close pass, so CSI and enum coexist (CSI simply piggybacks) —
  better than the originally-planned exclusive-consumer interleaving.

### 2.8 Gossip Mesh (`mod/gossip`)
- **In:** `EVT_OBSERVATION`, `EVT_VPET_MOOD`, `EVT_ANOMALY`; inbound ESP-NOW frames.
- **Out:** ESP-NOW broadcasts (via `espnow_io`); re-published inbound records as
  origin-tagged `EVT_OBSERVATION` so local BLE/vpet see swarm data too.
- **Contract:** owns the gossip packet format (§4), seen-cache (loop avoidance),
  TTL/relay logic, and the LoRa bridge hook. TX only during mesh windows on the home
  channel. Novelty-only. Removable — swarm just loses this relay.
- **Core:** 1 (logic), 0 (`espnow_io`).

### 2.9 Encrypted Messaging / Identity (`proto/crypto`, `core/identity`, `mod/msg`)
- **In:** QR-paired identity material; plaintext to protect; ciphertext in.
- **Out:** AEAD-wrapped payloads; decrypted payloads inbound.
- **Swarm seal:** `crypto_seal(buf)` / `crypto_open(buf)` (`proto/crypto`, AES-128-GCM) used by
  `gossip` before TX / after RX. Holds the swarm key (§5). If disabled, gossip falls back to
  authenticated-plaintext or drops per config — core loop unaffected.
- **Directed messaging (MVP #8):** `core/identity` owns the per-BEE X25519 keypair (NVS) +
  friend store; `proto/crypto` `crypto_dm_*` does X25519→HMAC-SHA256→AES-256-GCM; `proto/msg`
  is the `MT_MSG` frame. Transport is `gossip` (relay-blind) bridged to the phone-link by
  `core/msg_box`; seal/open lives in `ble_bridge`. See §5.4.
- **Core:** 1; uses ESP32-S3 hardware AES.

### 2.10 VPet (`mod/vpet`)
- **In:** the event bus (scans, threats, deauth, gossip proximity, user interaction).
- **Out:** `EVT_VPET_MOOD` / `EVT_VPET_STATS`.
- **Contract:** pure consumer/integrator — **never touches the radio**. Maps event types
  to the 4 stats, computes mood, enforces stasis (§6). Persists the 4 stats packed into one
  **NVS u32** (`CFG_VPET_STATS`), not LittleFS — the right store for a few bytes, and
  arduino-esp32's LittleFS doesn't link under our IDF 4.4 sdkconfig anyway (LittleFS stays
  reserved for real blobs: identity keys, PCAP, ducky payloads). Fully removable; nothing
  depends on it.
- **Core:** 1 (low prio).

### 2.11 BLE Bridge / Queen link (`mod/ble_bridge`)
- **In:** `EVT_OBSERVATION`, vpet, telemetry; phone control writes.
- **Out:** GATT notifications (chunked scan data, telemetry, vpet); publishes
  `EVT_CONFIG`/`EVT_COMMAND` from phone writes.
- **Contract:** GATT peripheral (§7). Chunks/paginates large datasets; raises
  backpressure to the Radio Manager during bulk transfer. Removable → device runs
  headless (still meshes and scans).
- **Core:** 1.

### 2.12 LoRa Relay (`mod/lora`, optional)
- **In:** hot-detected SX1262 on SPI at boot; gossip records to bridge.
- **Out:** LoRa frames carrying the *same* gossip TLVs (§4.4); inbound LoRa → gossip.
- **Contract:** `init()` returns `false` if no SX1262 on the bus → module silently
  absent, **zero code paths elsewhere change** (gossip has a transport-registration
  hook; no transport registered = LoRa never referenced).
- **Core:** 1 + SPI.
- **⚠ Pin caveat (§3.4):** the Xiao's default SPI is IO8/IO9/IO10, but **IO9/IO10 are
  flash-connected** — do not assume the default bus is free for the SX1262. The WIO
  SX1262 is a plug-on module for the Xiao header, so Seeed routes it deliberately;
  `mod/lora` must take its CS/BUSY/DIO/RESET + SPI pins from **Seeed's official WIO
  SX1262 wiring guide**, verified against the actual GPIO numbers (board silkscreen
  labels do not always match ESP32-S3 GPIOs), not from the default-SPI assumption.

### 2.13 USBEE / HID Keystroke Automation (`mod/usbee`, optional)
- **In:** DuckyScript payloads and a run/stop command from the app. **Order-only** (like
  `deauth`, §2.4.1): a `CMD_USBEE_RUN` fires the on-device payload; the app warns + confirms
  first. No separate arm flag — whether keystrokes actually reach the host is decided by
  `CFG_USB_MODE` (hid = live injection, cdc = audited dry-run).
- **Out:** USB HID keyboard/mouse reports to the host the BEE is plugged into (real HID
  build only); run status/progress events on the bus.
- **Contract:** claims **USB in HID mode** — mutually exclusive with the CDC serial
  console (`pcap` no longer competes for USB; it writes to SD, §2.6). Parses DuckyScript
  (`STRING`, `DELAY`, `GUI/CTRL/ALT/SHIFT` combos, `REM`, raw
  keycodes) on Core 1 and emits HID reports via TinyUSB (real build only). `caps = USES_USB`;
  no radio, no bus producers beyond status — fully removable, nothing else references USB HID.
- **Core:** 1.
- **USB is a modal resource — mirror the radio (§0).** CDC-ACM (serial console / flashing)
  and HID (USBEE) are two mutually-exclusive *roles* of the one USB-C port; charging is
  electrical and works in either. The role is a boot-honored NVS flag (`CFG_USB_MODE`,
  default **cdc**), and it is **set from the app** — `CFG_USB_MODE` is BLE-settable (a modal
  port selector, not a fire control). A write persists the flag and **reboots** to re-enumerate into
  the target role (runtime composite CDC↔HID swapping under TinyUSB is fiddly and eats debugging
  days); the bonded phone reconnects a few seconds later in the new mode. Seamless no-reboot
  switching is v1.1 (§9). This preserves a clean "one active USB consumer" rule, the exact
  analogue of the radio's "one active WiFi consumer."
- **Trigger it from your pocket.** Radio/BLE is independent of the USB role, so the Queen phone
  switches the BEE into Ducky mode and triggers a payload over BLE *while the BEE is plugged
  into the host under test* — same `EVT_COMMAND` plumbing as every other control, no new mechanism.
- **Ethics/legal:** order-only (never auto-fire), app-confirmed, runs only operator-loaded scripts
  against a host you own or have consent to test, and really types only in Ducky mode (else
  audited dry-run). This is a standard pentest automation technique — it is for in-scope hosts,
  never arbitrary venue machines, which is exactly what the Goons watch for. A bounded
  proof-of-concept control like `deauth` (§2.4).
  Self-logs every run. An optional physical-button trigger, if fitted, must use a safe
  GPIO from §3.4.
- **As-built (pure-IDF build, 2026-07-21):** real HID works. `mod_idf/usbee_idf` drives a
  boot-keyboard through `esp_tinyusb` (`mod_idf/hid_usb.c`); when `usb.mode==hid` a RUN really
  types, and when `usb.mode==cdc` the SAME parser runs as an audited dry-run (logs the keystrokes
  it would send). This is what the retired dual `arduino+espidf` build could never do: two
  TinyUSB copies (arduino-esp32's + esp_tinyusb) collided at link, so it was dry-run-only. Since
  the dual-stack retirement the pure-IDF image is the only build, so this is simply how usbee
  works now — no `-DBEE_USBEE_HID` flag or interim CDC caveat. **Payload store:** payloads load
  from the SD card (`/scripts/default.txt`, see core/storage) with a compiled-in default fallback;
  the earlier RAM-buffer/BLE-push MVP path is superseded by the SD store.

---

## 3. Data flow, memory & power

### 3.1 One scan result → three destinations
A single beacon becomes a phone payload, a gossip packet, and a stat tick. The key
point: **serialization/compression happens at each boundary, not at the source.** The
source emits one canonical record; each consumer serializes for its own transport.

```
  802.11 beacon (air)
        │  promiscuous RX callback  [Core 0, ISR-like: COPY ONLY]
        ▼
  raw-frame ring (internal RAM, DMA)
        │  rx_pump: minimal parse → bee_observation_t   [Core 0→1]
        ▼
  bus_publish(EVT_OBSERVATION)             ← ONE record, no serialization yet
        │
        ├───────────────► ble_bridge   [Core 1]
        │                   • dedup vs phone's last-sent set
        │                   • pack compact TLV, batch N records
        │                   • CHUNK to fit BLE MTU, seq-number, notify
        │                   → (a) BLE payload to phone
        │
        ├───────────────► gossip       [Core 1]
        │                   • (origin,seq) novel? else drop
        │                   • encode TLV, crypto_seal (AES-128-GCM, swarm key)
        │                   • fit 250B ESP-NOW frame, set TTL/hop
        │                   • TX during mesh window on home channel
        │                   → (b) gossip packet to peers
        │
        └───────────────► vpet         [Core 1]
                            • OBS_WIFI_AP & novel      → Forage    += f()
                            • flags.is_rogue_suspect   → Alertness += f()
                            • no serialization; just integrates
                            → (c) vpet stat update
```
- **Compression/pagination** lives entirely in `ble_bridge` (batch + TLV + chunk) and
  `gossip` (TLV + seal + MTU-fit). Producer and bus stay format-agnostic, so a new
  consumer or producer needs no changes elsewhere.
- **Inbound symmetry:** a gossip record from a peer is decoded, re-published as
  origin-tagged `EVT_OBSERVATION`, and flows to `ble_bridge` and `vpet` exactly like a
  local one. The phone sees the *whole swarm* through one pipeline — this is what
  "JUICES" the Queen.

### 3.2 Memory budget
**Internal SRAM (~320 KB usable) — hot, DMA-capable, scarce.** WiFi/BT stack (~50–80 KB),
task stacks, DMA raw-frame ring (64–128 KB), lwIP buffers for netscan. Rule: only
DMA-touching and latency-critical data here. WiFi/SPI DMA generally can't target PSRAM
directly, so RX buffers are internal and *copied* to PSRAM for staging.

**PSRAM (8 MB) — bulk, bursty, non-DMA.**
| Consumer | Budget | Notes |
|---|---|---|
| PCAP ring | 512 KB–1 MB | drained to SD fast; sized to bridge card-write stalls |
| CSI scratch + history | 256 KB | windowed matrices; never persisted |
| AP/STA/BLE tables | 128–256 KB | dedup maps, LRU-evicted |
| Gossip seen-cache | 64 KB | (origin,seq) LRU, thousands of entries |
| BLE tx staging | 64 KB | pending chunk queues |
| Headroom | remainder | fragmentation slack; never assume all 8 MB usable |

**Flash — 8 MB, confirmed.** The Xiao ESP32-S3 ships **8 MB** (the "16 MB" hardware line
was wrong and has been corrected in `CLAUDE.md`). Single-image layout — there is no room
for dual OTA slots alongside a useful LittleFS:
```
  nvs        24K   | toggles, counters, home channel, usb.mode, packed vpet stats
  phy_init    4K
  factory   ~2.5M  | single app image
  littlefs  ~5M    | identity+peer keys, fingerprint cache, rolling log, ducky payloads
```
**OTA-over-BLE is therefore v1.1** — a firm cut, not a maybe: dual slots need ~2× the app
image, which does not fit at 8 MB alongside LittleFS. MVP flashes over USB-C (not a
bottleneck per the brief), so the flash buys LittleFS instead of a second slot.

**LittleFS holds only what must survive reboot:** identity keypair + paired-peer public
keys, optional AP-fingerprint cache, small rolling event log. (The small vpet stats live in
NVS — §2.10; DuckyScript payloads and PCAP files live on the removable SD card under
`/scripts` and `/pcaps` — §2.6/§2.13, not internal flash.) **Never PCAP** (to SD) and
**never raw CSI** (ephemeral) in internal flash.

### 3.3 Power model & how power-save meets active scanning
Three modes, each a coherent (radio + vpet) posture, chosen by config/app or entered
automatically on low battery / inactivity:

| Mode | Radio | Draw / life | VPet |
|---|---|---|---|
| **ACTIVE** | full superframe, continuous scan/PCAP/CSI | ~200 mA, ~2–4 h | full gains |
| **PATROL** | short scan bursts + mesh windows, modem-sleep between | ~50 mA, extended | reduced gains |
| **DORMANT** | radio off except periodic ESP-NOW beacon (heartbeat every N s), light-sleep otherwise | ~20 mA, long | **stasis** |

- Power-save = **light sleep**, not deep sleep: light sleep retains RAM and BLE/mesh
  state and wakes fast for the next beacon window. Deep sleep would drop BLE and lose
  swarm presence — reserved for shipping/storage.
- **Interaction with scanning:** the superframe *is* the power lever. PATROL lengthens
  the sleep portion of each cycle and shortens scan dwell, but preserves the mesh
  rendezvous window so the BEE stays a swarm member while mostly asleep. DORMANT keeps
  only the beacon window.
- **Stasis is DORMANT's vpet face:** no permadeath — a dormant BEE gains nothing, loses
  nothing, and "breaks out" to PATROL/ACTIVE the moment it scans or is handled. One
  underlying state, two vocabularies (power / game).

### 3.4 Board-specific pin & RF constraints
Firmware-relevant facts from the Xiao ESP32-S3 hardware reference. These bound what the
architecture can assume about GPIO and radio reach.
- **Safe GPIOs for new peripherals** (buttons, LEDs, status pins): IO2, IO4, IO5, IO6,
  IO7, IO8, IO21. **Avoid** IO3 (JTAG strapping), IO9/IO10 (flash-connected), IO20 (USB
  D+). Any module wiring a pin must draw from the safe list, and pin definitions must use
  real ESP32-S3 GPIO numbers, not board silkscreen labels (they differ).
- **LoRa SPI** overlaps flash pins — see §2.12; take pins from Seeed's WIO SX1262 guide.
- **Antenna is the RF risk (see §8.6).** The built-in PCB antenna is weak for an
  RF-heavy tool, the 3D case attenuates further, and pre-Aug-2025 stock has a known
  antenna defect. The mesh design (home-channel rendezvous, relay depth, "long-range"
  LoRa hubs) assumes *adequate* reach; on the bare PCB antenna, expect shorter ESP-NOW
  range than the nominal ~100 m and size `max_relay_depth` accordingly. Relay/LoRa hub
  units should carry an external U.FL antenna. The U.FL connector is rated ~30 mates and
  is fragile — solder once, don't hot-swap during dev.

---

## 4. Gossip protocol spec

Transport-agnostic records inside a **250-byte ESP-NOW payload**. LoRa carries the
identical records over a different frame; the core protocol never changes. Message-type
codes match [`PROTOCOL.md`](PROTOCOL.md) (`0x01` scan, `0x02` threat, `0x03` vpet,
`0x04` message).

### 4.1 Frame layout (ESP-NOW, ≤250 B)
```
 offset  size  field
 0       1     magic   0xBE
 1       1     version (4b) | flags (4b: encrypted, has_lora_origin, batched, ...)
 2       1     msg_type          (0x01 scan | 0x02 threat | 0x03 vpet | 0x04 message)
 3       2     origin_id         (16-bit short id assigned at pairing; maps to MAC)
 5       2     seq               (per-origin monotonic; wraps — seen-cache handles it)
 7       1     ttl               (max relay hops remaining)
 8       1     hop_count         (hops so far; diagnostics / relay-depth guard)
 9       ...   payload           TLV records, packed
 ...     12    nonce             (if encrypted)
 ...     16    AEAD tag          (if encrypted)
```
Header 9 B; AES-128-GCM overhead 28 B (nonce+tag) → **~213 B** for TLV payload. Room for
several observations per frame; batching amortizes header + crypto cost.

### 4.2 Payload TLVs
Each record: `type(1) len(1) value(len)`, mirroring `obs_kind_t` plus MOOD/STAT/THREAT.
A compact AP record ≈ 6 (MAC) + 1 (rssi) + 1 (ch) + up to 32 (ssid, often omitted for
already-shared APs) ≈ 8–40 B → 5–20 records/frame. `gossip` prefers MAC-only deltas for
known APs (novelty = only the new thing).

### 4.3 Loop avoidance & relay
- **Seen-cache:** LRU set keyed on `(origin_id, seq)`. On RX: present → **drop, don't
  relay** (this is both loop avoidance *and* novelty filtering); absent → insert, process
  locally, consider relaying.
- **Relay/TTL:** if `ttl > 0` and `hop_count < config.max_relay_depth`, decrement `ttl`,
  increment `hop_count`, rebroadcast in the *next* mesh window with **random jitter** to
  avoid the collision storm of everyone relaying at once. `max_relay_depth` is
  configurable (default 3) to bound swarm-wide chatter.
- **Timestamps:** records carry origin's local `ts_ms`; receivers store relative age, not
  absolute time (no global clock). Ordering/novelty use `seq`, not wall-clock. (This
  supersedes the "clock sync" section of `PROTOCOL.md`; phone-set time is display-only.)

### 4.4 LoRa extension (no core-protocol change)
A LoRa node registers as a second **transport** in the gossip engine. On a novel record
it emits both an ESP-NOW frame and a LoRa frame carrying the *same TLV payload* (LoRa's
larger MTU aggregates more records + a `has_lora_origin` flag). Inbound LoRa records
enter the *same* seen-cache keyed on `(origin,seq)`, so ESP-NOW and LoRa copies dedup
against each other automatically. LoRa nodes become long-range relay hubs bridging
ESP-NOW islands; a swarm with zero LoRa modules behaves identically minus the range. The
engine only knows "transports" — it never special-cases LoRa.

---

## 5. Encrypted messaging spec

**Threat model for MVP:** keep swarm traffic confidential + **authenticated** among
paired BEEs, resist casual sniffing/injection at DEFCON. *Not* a nation-state-grade
routed private-messaging system — that's v1.1.

### 5.1 Identity & pairing (QR, out-of-band)
- Each BEE holds a long-term **X25519** keypair (identity). The public key (+ short_id)
  is the QR code. Pairing = the phone scans the QR (BEE↔BEE via the phone as courier) and
  provisions public keys. Physical proximity is the authentication (you photographed the
  actual badge) — Reticulum-style self-authenticating identities.
- **Swarm key:** for MVP the whole swarm shares one symmetric **swarm key** derived
  (HKDF) from a pairing secret distributed at hand-out. Gossip is sealed under the swarm
  key so any member can read/verify swarm traffic. Pragmatic: broadcast gossip to N peers
  with per-pair keys is an N² key-management nightmare in four weeks.

### 5.2 Encryption scheme — revises `PROTOCOL.md`
- **AEAD: AES-128-GCM** (upgrade from the AES-128-CTR named in `PROTOCOL.md`). CTR is
  **unauthenticated** — anyone can flip bits or inject frames into the mesh, which is
  unacceptable in a hostile RF room. GCM adds authentication/tamper-detection at
  negligible cost because the **ESP32-S3 has a hardware AES accelerator** driving the GCM
  core. Same 128-bit key family already chosen; 12-byte nonce (counter + origin salt,
  never reused per key), 16-byte tag, ~28 B overhead fits the 250-B budget.
- **Key agreement (pairwise, directed messages — MVP #8):** X25519 ECDH → **HMAC-SHA256
  KDF** (domain label `"PROJECT-BEE-DM-v1"`; HMAC over `mbedtls_hkdf` to avoid a
  `CONFIG_MBEDTLS_HKDF_C` build dep) → per-peer **AES-256-GCM** directed-message key. The
  static ECDH secret is derived once per peer and cached; X25519 runs in software (mbedTLS
  curve25519) at pairing/first-use only, so no hot-path cost; SHA/AES are hardware-accelerated.
  Implemented in [`proto/crypto`](../firmware/src/proto/crypto.h) (`crypto_dm_*`) +
  [`core/identity`](../firmware/src/core/identity.h); the directed frame is
  [`proto/msg.h`](../firmware/src/proto/msg.h) (`MT_MSG` 0x04). Reliable delivery (ACK + retry +
  SD store-and-forward) landed in M6 (§5.4); forward secrecy is still deferred to v1.1.
- **Why not ChaCha20-Poly1305:** correct choice *without* AES hardware; here the S3's AES
  engine makes AES-GCM faster and lower-power. ChaCha20-Poly1305 is the documented
  fallback for board variants lacking the accelerator.
- **Why not full Reticulum:** we borrow its identity/self-authentication model, not its
  transport/routing stack — weeks of work, unnecessary for broadcast gossip. Out of scope.

### 5.3 Ships vs deferred
- **MVP:** swarm-key AES-128-GCM sealed gossip + QR identity provisioning + replay
  resistance via `(origin,seq)` + nonce discipline; **plus directed 1:1 messaging** (MVP #8)
  — pairwise X25519 → AES-256-GCM, the `MT_MSG` (`0x04`) frame double-sealed inside the swarm
  envelope (swarm relays blind, only the recipient decrypts). Phased M0–M6; see §5.4.
- **v1.1:** key rotation and forward secrecy for directed messaging. Deferred because they are the
  crypto time-sinks and aren't needed for the launch demo. (Delivery ACKs/receipts + retry + SD
  store-and-forward already landed in **M6** — the directed path is reliable, not fire-and-forget.)

### 5.4 Directed messaging build phases (MVP #8) — all implemented
- **M0** ✅ — crypto core (`crypto_dm_keygen/derive/seal/open`) + `core/identity` (per-BEE
  X25519 keypair in NVS, `node_id == gossip origin_id`, ≤32-friend store). Hardware-validated.
- **M1** ✅ — wire contract: `proto/msg.h` (`MT_MSG` frame) + the Messaging BLE service (§7.1) +
  Dart mirror + parity tests.
- **M2** ✅ — transport (NOT a standalone `mod/msg` — that plan was dropped): a bounded shared
  service `core/msg_box` (two best-effort rings) hands DM frames between the phone-link and the
  mesh; `gossip` gained `emit_frame(msg_type,…)` and dispatches `MT_MSG` (peek `dest_id`, push to
  `msg_box.rx` iff ours, relay blind by `(origin,seq)` exactly like `MT_SCAN`).
- **M3** ✅ — the Messaging service in `ble_bridge` (Identity/AddFriend/SendMsg/MsgStream). Because
  plaintext only exists with a phone attached, **DM seal/open lives here** (not a separate module):
  SendMsg derives the key + AES-256-GCM-seals + packs → `msg_box.tx`; inbound drains `msg_box.rx`,
  opens, and notifies MsgStream. Inner-seal AAD = the 6-byte cleartext `{dest,src,msg_id}` header.
- **M4** ✅ — app QR pairing: `BeeIdentity.qrEncode/qrDecode` (`BEE1:` base64url), `qr_flutter` +
  `mobile_scanner` (both BSD-3-Clause), a phone-local persisted friend cache, and the CHAT tab's
  pairing surface (show-my-QR / scan-peer → AddFriend).
- **M5** ✅ — app chat UI: per-friend conversation view (bubbles, composer → SendMsg, live inbox
  from MsgStream). Threads are session-scoped (no on-phone history store yet).
- **M6** ✅ — reliable delivery (ACK + retry + SD store-and-forward). The `MT_MSG` frame gained a
  `kind` byte (DATA/ACK, folded into the seal AAD so an ACK is unforgeable); the inner-seal AAD is
  now the 7-byte `{dest,src,msg_id,kind}`. SendMsg carries an app-assigned `msg_id`; `ble_bridge`
  holds a pending table and rebroadcasts each DATA on a backoff until the recipient ACKs, then
  notifies the new **MsgStatus** char (`BEE00505` `{msg_id,state}`) → the app shows *sending →
  delivered/failed*. The receiver dedups on `(src,msg_id)`, and when the phone is away durably
  queues to `/sdcard/msgq` (idempotent per-`(src,msg_id)` file), ACKing on acceptance and
  delivering on reconnect. Inbound draining runs whether or not a phone is attached (so ACKs flow
  and SD queuing happens with the phone away).
- **Remaining:** on-hardware validation of the full path (2 BEEs + 2 phones).

---

## 6. VPet ↔ gossip integration (no competing protocol)

Rule: **mood and stats are just more gossip record types, carried by the same engine.**
There is no second network.

- **Four legible stats, each 1:1 with a real driver.** `vpet` subscribes to the existing bus.
  Every stat has exactly one source so the phone can show it honestly:
  - **FORAGE** ← ordinary discoveries (novel AP/STA/BLE/port). The whimsical "finding nectar"
    stat — rises as the BEE explores.
  - **ALERTNESS** ← danger: anomalies, rogue-AP suspects, CSI motion, deauth. The vigilance stat.
  - **BOND** ← operator care (petting), **anti-farmed**: pet gains use diminishing returns keyed
    on time-since-last-care and are capped per rolling window, so mashing yields ~0; a slower
    decay means it rewards consistent attention, not a spam session. (Replaces the incoherent
    "Courage" — active-test readiness is a per-session armed flag, not a grind stat.)
  - **RESONANCE** ← swarm proximity + mood contagion (receiving peer records/moods = swarm near).

  Earning stats generates **no** network traffic — it's a side effect of events already flowing.
- **Mood is honest, not `avg(stats)`.** `compute_mood()` picks the flavour from the dominant
  *recent* driver — a discovery pulse → CURIOUS, a danger pulse → ALERT/AGITATED/FIERCE by
  intensity, quiet → CALM, stasis → DORMANT. A short-term arousal/pulse accumulator stays
  internal (no wire byte). The app shows the real mood string **plus a one-line "why"** derived
  from the stat vector, so the mood is legible without faking stat→mood math.
- **Mood propagates as a `0x10` MOOD TLV.** Periodically (cadence = `CFG_BEACON_MS`, the Stealth
  knob) and on significant change `vpet` publishes `EVT_VPET`; `gossip` treats it exactly like an
  observation — dedup by `(origin,seq)`, TTL, relay, seal. Nothing vpet-specific touches the wire
  beyond a type byte. The 6-byte layout is `{mood, forage, alertness, bond, resonance, stasis}`;
  byte order is unchanged from the pre-rework encoding, so old and new BEEs interoperate.
- **Mood contagion = a merge on receive.** When a peer's mood record arrives, `vpet` nudges its
  own arousal toward the neighbour's (infection only excites — a calm peer never drags an alert
  BEE down); presence lifts Resonance. Resonance thereby literally *is* "swarm influence,"
  closing the loop between stat and mechanic.
- **Stealth Mode (`CFG_BEACON_MS`).** The presence/mood beacon cadence is a non-gated config knob
  with named presets — Lively ~5s / Normal ~15s / Stealth ~60s / **Dark = 0**. In Dark the BEE
  originates **no** gossip frames (`gossip` skips origination when the key is 0) — it goes
  mesh-silent while still listening, relaying, and updating its own local vpet + phone GATT view.
  This lets a solo BEE limit its RF footprint without losing its own screen.
- **Attribution over BLE (`TLV_ORIGIN 0x20`).** `gossip` already re-publishes peer records on the
  bus stamped with `origin_id`; `ble_bridge` now surfaces that to the phone by emitting a
  `TLV_ORIGIN` marker into the ScanStream whenever the forwarded origin changes, and by forwarding
  peer MOOD records too. The phone attributes peer scans/moods to specific swarm members
  (Swarm Intel) instead of flattening them. See PROTOCOL.md.
- **Stasis in the mesh:** a DORMANT BEE still emits heartbeat/mood beacons (so the swarm
  and the Queen know it exists) but its stats don't move. It reads as "encased in amber"
  on the app and resumes on activity — same state, no special protocol.

---

## 7. BLE app interface contract (Flutter Queen)

GATT peripheral. MTU negotiated up front (target 247–517) to shrink chunk counts. Custom
128-bit UUIDs (base `BEE0xxxx-…`); standard chars where they exist.

### 7.1 Services & characteristics
**Control Service** (`BEE0-0001`)
- `Command` (write w/resp) — `{op, args}`: start/stop scan, set mode
  (ACTIVE/PATROL/DORMANT), channel hop/lock, scan intensity, deauth FIRE (explicit target),
  run/stop USBEE payload, trigger pairing. Publishes `EVT_COMMAND`.
- `Config` (read/write) — toggles, home channel, thresholds, and **`CFG_USB_MODE`** (the modal
  USB port selector, cdc/hid; a write reboots the BEE to re-enumerate). `cfg_key_is_gated()`
  refuses only `CFG_DEAUTH_TEST_MODE`/`CFG_USBEE_ARMED` (vestigial; see §2.4.1).
- `NetscanTarget` (write) — `{ssid_len, ssid, pass_len, pass}`: the operator's picked
  network for `netscan` to join, instead of auto-resolving the strongest OPEN AP. Landed
  in a **RAM-only** store (`core/netscan_target`, never flashed); `netscan` prefers it
  over the auto/OPEN-only path. The characteristic is `WRITE_ENC`, so creds cross an
  **encrypted** (LE Secure Connections, Just Works bonded) link — a passive sniffer can't
  read them. Not yet MITM-authenticated; QR/OOB pairing is the tracked hardening. Empty
  write clears it.
- `NetscanStatus` (notify) — `{state, reason, hosts, ports, ip[4], ssid}`: a netscan run's
  live progress/outcome (connecting → scanning → done/failed), so the phone can show
  whether a scan joined and what it found. Fed by `netscan`'s `TOPIC_STATUS` events.
- `Status` (notify) — 3 bytes `{radio_mode, channel, caps}`. Byte 2 `caps` is READ-ONLY
  capability/mode flags: bit0 deauth present, bit1 Ducky-(hid)-mode-live (a USBEE RUN will
  really type). The phone reads these to drive the STINGER tab; it cannot set them.

**Scan Data Service** (`BEE0-0002`) — bulk path
- `ScanStream` (notify) — chunked record frames (§7.2).
- `ScanControl` (write) — pagination/backpressure: `{request_page, ack_upto_seq,
  reset_cursor, filter}`. The phone drives the pace.

**Telemetry Service** (`BEE0-0003`)
- `Battery` (notify) — standard Battery Level `0x2A19`.
- `Metrics` (notify) — RSSI summary, uptime, swarm-peer count, frame-drop counters.

**VPet Service** (`BEE0-0004`)
- `Stats` (read/notify) — 4 stats + mood + stasis flag.
- `Interact` (write) — user interaction events feeding stat gains.

**Messaging Service** (`BEE0-0005`) — directed 1:1 (MVP #8, §5.4). The BEE owns the X25519
key and does all sealing/opening; the phone is a terminal that never touches ciphertext.
- `Identity` (read) — `{node_id(u16), pubkey[32]}`, rendered as a QR for pairing.
- `AddFriend` (write, `WRITE_ENC`) — `{node_id(u16), pubkey[32]}` scanned from a peer's QR.
- `RemoveFriend` (write, `WRITE_ENC`) — `{node_id(u16)}` unpair: the BEE drops the peer's key from
  its NVS friend table (bounded at 32), reclaiming the slot so pairing can't silently fill it.
- `SendMsg` (write, `WRITE_ENC`) — `{dest_id(u16), msg_id(u16), text(utf8 ≤160)}`; the app assigns
  msg_id, the BEE seals + sends over the mesh and retries until ACKed, plaintext never persists.
- `MsgStream` (notify) — `{src_id(u16), msg_id(u16), len(u8), text}`, already decrypted.
- `MsgStatus` (notify) — `{msg_id(u16), state(u8)}` delivery receipt (M6): `0x00` delivered,
  `0x01` failed.

### 7.2 Chunking large scan datasets
BLE notifications are small (≈ MTU−3 bytes). Big tables use an app-layer frame:
```
 byte 0    flags        (FIRST | LAST | MORE)
 byte 1    chunk_seq
 byte 2-3  total_chunks (0xFFFF = streaming/unknown)
 byte 4-5  payload_crc16
 byte 6..  TLV records  (same TLV vocabulary as gossip — one serializer reused)
```
- **Batching:** `ble_bridge` accumulates novel records and ships MTU-sized chunks; the
  phone reassembles by `chunk_seq` until `LAST`.
- **Backpressure:** the phone `ack`s via `ScanControl`; the bridge holds further chunks
  until acked (bounded PSRAM staging). Prevents notification overrun and signals the
  Radio Manager to throttle WiFi TX during transfer (§1.2).
- **Reuse:** the TLV format is *identical* to gossip's — one serializer serves both phone
  and mesh. Fewer code paths for a solo dev.
- **L2CAP CoC** (connection-oriented bulk channel) would be faster for large dumps but is
  **v1.1** — notification-chunking is simpler and enough for MVP volumes.

---

## 8. Risk list — what bites in week 3–4, and the cheaper way out

1. **Radio Manager / superframe (highest risk).** A real time-sliced scheduler keeping
   sniffing, mesh, and BLE all happy is the hardest thing here and most likely to eat
   week 3. **Cheaper:** ship **modal, not concurrent** — one active WiFi consumer chosen
   by the app, fixed coarse mesh windows. You lose "scan + CSI simultaneously"; you gain a
   thing that works. Build modal first; add concurrency only if time remains.

2. **ESP-NOW channel vs channel-hopping scans.** ESP-NOW needs all peers on one channel;
   enum wants to hop; CSI wants to lock. Get it wrong and the mesh silently dies whenever
   scanning runs — a brutal week-4 "why is the swarm empty" bug. **Cheaper:** a fixed
   **home channel** for the mesh; scanning hops only inside its slice and always returns
   home for the rendezvous window. If that slips, restrict the demo to "mesh OR
   deep-scan," toggled.

3. **BLE + WiFi coexistence under load.** Heavy WiFi TX (deauth bursts, PCAP promiscuous)
   starves the shared radio and drops the phone's BLE link mid-transfer — very visible on
   stage. **Cheaper:** the backpressure flag (§1.2/§7.2) throttling WiFi TX during BLE
   bulk transfer, plus transferring scan data in bursts *between* scan windows. Prioritize
   the Queen link over raw scan throughput.

4. **Crypto scope creep.** Pairwise sessions + swarm key + Reticulum routing + rotation is
   a swamp, and subtle crypto bugs surface exactly when you're out of time. **Cheaper:**
   MVP ships **one swarm key, AES-128-GCM, QR-provisioned** (§5.3). Defer all
   pairwise/routed private messaging to v1.1. Don't invent routing.

5. **PCAP throughput to SD.** Full-rate promiscuous capture in DEFCON's RF soup outruns
   SD-card write bandwidth and the PSRAM ring, dropping frames or hanging the drain task.
   **Cheaper:** **snaplen truncation + prefilter + rate cap** on by default; market it as
   "targeted/filtered capture," not wire-speed tcpdump. A clean truncated capture beats a
   stuttering full one.

6. **Weak PCB antenna vs. an RF-heavy swarm (hardware, §3.4).** The Xiao's onboard
   antenna is marginal for heavy scanning, the 3D case attenuates it, and pre-Aug-2025
   stock has a known antenna defect — so the swarm can be range-starved on stage even
   though the firmware is correct, which reads as "the mesh doesn't work." This one bites
   at the venue, not in the codebase. **Cheaper:** bench-test RF range on all 50 units
   before DEFCON (flag old/secondhand stock); fit **U.FL external antennas** on the
   relay/LoRa hub units that carry the swarm; vent or use RF-transparent filament near
   the antenna zone and test signal with the case on before finalizing the print; keep
   `max_relay_depth` and beacon interval tunable so range can be traded for coverage in
   the field.

*Baked-in deferral:* **OTA** is v1.1 (dual-slot flash cost at 8 MB, §3.2) — USB-C
flashing covers the 50 units, so it's a safe cut.

---

## 9. Explicitly deferred to v1.1 (and why)
- SYN-stealth / OS-fingerprint scanning — raw-socket complexity; connect-scan ships.
- Directed-messaging hardening: key rotation, forward secrecy — the crypto time-sinks. (Directed 1:1 messaging is **MVP #8**, §5.4; ACKs/delivery receipts + retry + SD store-and-forward landed in **M6**; only key-rotation/forward-secrecy defer.)
- L2CAP CoC bulk BLE channel — notification-chunking suffices for MVP volumes.
- OTA-over-BLE — flash budget on 8 MB; USB-C flashing covers launch.
- Concurrent multi-consumer WiFi (CSI + enum together) — needs the full scheduler.
- **USBEE HID/TinyUSB build** (real keystroke injection) — sdkconfig-level bring-up for
  TinyUSB/HID under IDF 4.4 dual arduino+espidf; v1.0 ships `mod/usbee` as audited dry-run
  engine only (parses, logs, no injection). Seamless no-reboot USB CDC↔HID mode switching is
  also v1.1 (see §2.13).
- DNS sniffing, rogue-AP heuristics, geolocation, raid boss, leaderboard — post-launch per
  the roadmap; each attaches as a new module + new TLV type with **no core changes**,
  which is the whole point of the bus/gossip design.

## 10. Build order (solo, 4 weeks)
Front-loads the risky shared plumbing; features land incrementally on top.
1. Core: bus, module registry, config, **Radio Manager (modal version)**.
2. `wifi_enum` + `ble_bridge` end-to-end — prove the pipeline (air → phone).
3. `gossip` + `espnow_io` + swarm-key crypto — prove the swarm.
4. `vpet` (pure consumer — cheap, high demo value).
5. `csi`, `pcap`, `deauth`, `netscan`, `usbee` as independent modules (any that slip are
   cut without breaking 1–4).
6. `lora` last (optional by construction).

Everything after step 2 is additive and removable, so a slipped module trims scope
instead of sinking the launch. That property — not any single feature — is what this
architecture optimizes for.

## 11. What this document revises in `PROTOCOL.md`
- **Encryption:** AES-128-**CTR** → AES-128-**GCM** (adds authentication; §5.2).
  ✅ *Applied to `PROTOCOL.md`.*
- **Clock sync:** global time-sync demoted to display-only; ordering/dedup use per-origin
  `seq`, not wall-clock (§4.3). *`PROTOCOL.md` frame header pointer updated; body wording
  still to reconcile before firmware freeze.*
- **Header:** adds explicit `magic`, `version`, `hop_count`, and AEAD nonce/tag framing
  (§4.1) while keeping the `0x01–0x04` type codes. `PROTOCOL.md` now points here as the
  authoritative frame layout.

---

*See [`PROTOCOL.md`](PROTOCOL.md) for message-type bodies and
[`FUNCTIONAL_REQUIREMENTS.md`](FUNCTIONAL_REQUIREMENTS.md) for the feature contract.*
