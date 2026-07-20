// core/evt.h — the one canonical record + the bus event that wraps it.
// ARCHITECTURE §2.1 / §3.1. Everything on the Event Bus is a fixed-size POD; no
// pointer to caller memory crosses the bus except a ref-counted PSRAM blob handle
// (bulk PCAP/CSI only). Keep this header dependency-free (plain C types).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>

// ---- Topics (bitmask: a subscriber ORs the ones it wants) --------------------
typedef enum {
  TOPIC_OBSERVATION = 1u << 0,  // bee_observation_t from any sensing module
  TOPIC_VPET        = 1u << 1,  // mood / stats
  TOPIC_CONFIG      = 1u << 2,  // a config key changed
  TOPIC_COMMAND     = 1u << 3,  // control op from the phone (ble_bridge)
  TOPIC_STATUS      = 1u << 4,  // module/system status
  TOPIC_BLOB        = 1u << 5,  // PSRAM blob handle published (PCAP/CSI bulk)
} topic_t;

// ---- Canonical observation (ARCHITECTURE §2.1). kind is 1 byte, not a wide enum,
// so the record fits the budget. Provenance (origin/seq) lives in evt_t, not here:
// a local sensor never fills it; gossip stamps it when re-publishing peer records.
typedef enum : uint8_t {
  OBS_WIFI_AP = 0, OBS_WIFI_STA, OBS_BLE_DEV, OBS_PORT, OBS_CSI_EVENT, OBS_ANOMALY
} obs_kind_t;

// Flags packed into bee_observation_t.flags.
enum {
  OBSF_HIDDEN         = 1u << 0,
  OBSF_ENCRYPTED      = 1u << 1,  // WEP/WPA/WPA2/WPA3 present (coarse)
  OBSF_ROGUE_SUSPECT  = 1u << 2,
};

// OBS_ANOMALY subtype (bee_observation_t.anom.subtype). What kind of anomaly the sensing
// module flagged. wifi_enum produces all of these today (flood detector + rogue-device
// sniffers). New subtypes (CSI intrusion, etc.) slot in here without a wire change — the
// 12-byte TLV_ANOM already carries this byte. flags(=intensity) meaning is per-subtype:
// deauth/disassoc → frames-in-window; multi-SSID → distinct SSID count; pwn/pineapple → 0.
typedef enum : uint8_t {
  ANOM_DEAUTH     = 0,   // deauth-frame (fc 0xC0) flood dominant
  ANOM_DISASSOC   = 1,   // disassoc-frame (fc 0xA0) flood dominant
  ANOM_PWNAGOTCHI = 2,   // pwnagotchi beacon — src addr2 == de:ad:be:ef:de:ad (hard signature)
  ANOM_PINEAPPLE  = 3,   // beacon from a suspicious OUI (Pineapple/rogue vendor; spoofable hint)
  ANOM_MULTISSID  = 4,   // one BSSID advertising many SSIDs — KARMA / Evil-Twin behaviour
  // BLE-advertisement sniffers (mod/ble_scan) — mac = the device address, channel unused (0).
  ANOM_BLE_AIRTAG  = 5,  // Apple Find My tracker (AirTag-class): mfg 0x004C, offline-find type 0x12
  ANOM_BLE_FLIPPER = 6,  // Flipper Zero: mfg 0x0FBA, or service UUID 0x3081/0x3082/0x3083
  ANOM_BLE_SKIMMER = 7,  // card-skimmer serial module: advertised name HC-03 / HC-05 / HC-06
  ANOM_BLE_FLOCK   = 8,  // Flock Safety ALPR camera: XUNTONG OUI 0x09C8 in mfg data + "TN" serial
} anom_subtype_t;

typedef struct {
  obs_kind_t kind;      // 1
  uint8_t    channel;   // 1
  int8_t     rssi;      // 1
  uint8_t    _pad;      // 1
  uint8_t    mac[6];    // 6  AP/STA/BLE addr (or target for OBS_PORT)
  uint16_t   flags;     // 2
  uint32_t   ts_ms;     // 4  local monotonic capture time
  union {                                          // largest arm = ssid[33]
    struct { char ssid[33]; }                 wifi_ap;
    struct { uint16_t port; uint8_t proto; }  port;
    struct { uint16_t appearance; }           ble;
    struct { int16_t doppler_cq; }            csi;   // compact CSI-derived metric
    // OBS_ANOMALY: attack fingerprint. channel/rssi/flags(=intensity) are the shared
    // top-level fields; these two classify it. sources = distinct spoofed transmitter
    // MACs seen in the flood window (1 ≈ targeted, many ≈ band-wide/carpet spoof).
    struct { uint8_t subtype; uint8_t sources; } anom;
  };
} bee_observation_t;
static_assert(sizeof(bee_observation_t) <= 52, "observation record too large");

// ---- Small non-observation payloads ----------------------------------------
typedef struct { uint16_t key; int32_t value; } config_evt_t;   // which key changed
typedef struct { uint16_t op;  int32_t a, b;  } command_evt_t;  // phone control op

// Deauth fire order (ARCHITECTURE §2.4). Shares TOPIC_COMMAND with command_evt_t: `op`
// sits at offset 0 in both union arms, so a consumer dispatches on command.op and then
// reinterprets as deauth when op == CMD_DEAUTH_FIRE. Target is explicit — never auto-filled.
typedef struct {
  uint16_t op;            // == CMD_DEAUTH_FIRE
  uint8_t  bssid[6];      // AP being spoofed (addr2/addr3)
  uint8_t  client[6];     // victim STA (addr1); FF:FF:FF:FF:FF:FF = broadcast deauth
  uint8_t  channel;       // channel to burst on
  uint8_t  count;         // frames to send (clamped to the module's bounded burst)
} deauth_cmd_t;

// Phone control ops carried in command_evt_t.op (TOPIC_COMMAND).
typedef enum : uint16_t {
  CMD_VPET_INTERACT = 0x0010,   // user tapped/pet the bee (ble_bridge → vpet)
  CMD_DEAUTH_FIRE   = 0x0020,   // explicit deauth order (gated by deauth.test_mode)
  CMD_NETSCAN_START = 0x0030,   // connect to target + port scan (gated by netscan_en)
  CMD_NETSCAN_STOP  = 0x0031,   // abort an in-progress scan, disconnect, resume mesh
  CMD_BADUSB_RUN    = 0x0040,   // run the loaded DuckyScript (gated by badusb_arm + HID build)
  CMD_BADUSB_STOP   = 0x0041,   // abort an in-progress payload
} command_op_t;

// ---- Netscan status (mod/netscan → ble_bridge → phone) ----------------------
// Published on TOPIC_STATUS at each transition of a netscan run. The raw OBS_PORT
// records alone can't tell the phone "joined the AP but found nothing" from "never
// joined" — this event does. ble_bridge is the sole TOPIC_STATUS consumer today and
// forwards it verbatim over UUID_CHR_NETSCAN_STAT.
typedef enum : uint8_t {
  NS_ST_IDLE = 0,
  NS_ST_CONNECTING,   // associating + DHCP
  NS_ST_SCANNING,     // got an IP, sweeping the LAN
  NS_ST_DONE,         // run finished (reason flags an early stop)
  NS_ST_FAILED,       // never reached the scan (reason says why)
} netscan_state_t;

typedef enum : uint8_t {
  NS_REASON_NONE = 0,
  NS_REASON_NO_TARGET,  // no key picked and no OPEN AP to auto-join
  NS_REASON_NO_LEASE,   // radio busy — couldn't take the STA lease
  NS_REASON_NO_STA,     // radio never reached STA mode (or set_config failed)
  NS_REASON_JOIN,       // assoc/DHCP timed out (bad key, out of range, no DHCP)
  NS_REASON_ABORTED,    // CMD_NETSCAN_STOP or mid-run disassociation
  NS_REASON_DISABLED,   // the netscan_en gate is off (order refused)
} netscan_reason_t;

typedef struct {
  uint8_t  state;      // netscan_state_t
  uint8_t  reason;     // netscan_reason_t (meaningful on DONE/FAILED)
  uint16_t hosts;      // live hosts port-scanned so far (this run)
  uint16_t ports;      // open ports found so far (this run)
  uint8_t  ip[4];      // our leased IPv4 (a.b.c.d; 0.0.0.0 before DHCP)
  char     ssid[33];   // target network
} netscan_status_t;    // 43 B

// ---- VPet (ARCHITECTURE §2.12 / mod/vpet) -----------------------------------
// 4 stats, no permadeath: a neglected BEE enters stasis ("encased in amber") — mood
// DORMANT, stats frozen, no decay/guilt — and breaks out on any activity.
// Each stat maps 1:1 to a real driver: FORAGE←ordinary discoveries, ALERTNESS←danger
// (anomaly/CSI/rogue/deauth), BOND←operator care (anti-farmed), RESONANCE←swarm proximity.
typedef enum : uint8_t {
  MOOD_DORMANT = 0,  // in stasis
  MOOD_CALM,
  MOOD_CURIOUS,
  MOOD_ALERT,
  MOOD_AGITATED,
  MOOD_FIERCE,
} vpet_mood_t;

// Rides TOPIC_VPET. origin 0 = this BEE's own state (published on change + heartbeat;
// gossip carries it to the swarm, ble_bridge notifies the phone). origin != 0 = a peer's
// state gossip republished from a MOOD record — this is what drives mood contagion.
typedef struct {
  uint8_t mood;        // vpet_mood_t
  uint8_t forage;      // 0..100  b1  ordinary discoveries (novel AP/STA/BLE/port)
  uint8_t alertness;   // 0..100  b2  danger (anomaly/CSI/rogue/deauth)
  uint8_t bond;        // 0..100  b3  operator care (anti-farmed)
  uint8_t resonance;   // 0..100  b4  swarm proximity + mood contagion
  uint8_t stasis;      // 1 = amber/dormant
} vpet_evt_t;          // 6 B

// Ref-counted handle to a bulk buffer parked in a PSRAM ring. The bytes never ride
// the bus; only this handle does. Producer refs on publish, consumer unrefs on drain.
typedef struct { uint32_t id; uint16_t len; uint8_t ring; uint8_t _pad; } blob_handle_t;

// ---- The bus event -----------------------------------------------------------
// topic selects the active union arm. origin_id/seq are provenance: 0 == local;
// gossip fills them from the frame header when it re-publishes a peer's record.
typedef struct {
  uint16_t topic;
  uint16_t origin_id;
  uint32_t seq;
  union {
    bee_observation_t obs;
    config_evt_t      config;
    command_evt_t     command;
    deauth_cmd_t      deauth;
    vpet_evt_t        vpet;
    netscan_status_t  ns_status;
    blob_handle_t     blob;
    uint8_t           raw[52];
  } u;
} evt_t;
static_assert(sizeof(evt_t) <= 64, "evt_t must stay cheap to copy (<=64B)");
