// mod/netscan — network connection + nmap-like scanning (ARCHITECTURE §2.3, CLAUDE.md #2).
// The one module that CONNECTS (joins an AP) instead of sniffing. On an explicit
// CMD_NETSCAN_START it associates with a target, pulls an IP over DHCP, does a bounded
// TCP-connect sweep of the local /24 (RST-based liveness, like nmap -sn) and a common-port
// scan of each live host, and publishes one EVT_OBSERVATION{OBS_PORT} per open port
// (target IP in mac[0..3], port, proto) — which flows to the phone (TLV_PORT) and swarm.
//
//   * OPT-IN: does nothing unless CFG_NETSCAN_ENABLED. Default OPEN-ONLY (CFG_NETSCAN_OPEN_ONLY)
//     so auto-target only ever joins unencrypted APs — a safety rail, not an ethics gate.
//   * NEVER self-fires: a scan starts only on an explicit CMD_NETSCAN_START order.
//   * BOUNDED: whole run is time-boxed (NETSCAN_BUDGET_MS); the /24 sweep is skipped on
//     subnets larger than NETSCAN_MAX_HOSTS; live-host count is capped.
//
// Radio: holds a high-priority RADIO_WIFI_STA lease for the run. A connected scan can't
// leave the AP channel, so the radio manager SUSPENDS the mesh rendezvous while the lease
// is held (the node briefly leaves the swarm) and resumes on release. Delete this file +
// its registry line and the BEE can no longer join a network; sniffing is unaffected.
#include <Arduino.h>
#include <string.h>
#include "lwip/sockets.h"
#include "lwip/etharp.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"   // esp_netif_get_netif_impl → the lwIP struct netif*
#include "esp_event.h"
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "core/netscan_target.h"
#include "core/radio.h"

// ---- BENCH ONLY: prove the full connect→DHCP→scan→publish path without a phone. Fills a
// target + auto-fires one scan a few seconds after boot. MUST stay commented out in any
// shipped build — and never commit real credentials. (Same discipline as deauth's bench.)
// #define NETSCAN_BENCH_SSID "your-ap"
// #define NETSCAN_BENCH_PASS "your-pass"

static const char* TAG = "netscan";

// ---- tunables ---------------------------------------------------------------
#define NS_PRIO           11      // > wifi_enum(10): a scan preempts the sniffer, < pcap/deauth
#define NS_CONNECT_MS     15000   // give association + DHCP this long before giving up
#define NETSCAN_BUDGET_MS 45000   // hard ceiling on a whole run (mesh is suspended meanwhile)
#define NETSCAN_MAX_HOSTS 512     // skip the /24 sweep on subnets larger than this
#define NS_ALIVE_CAP      24      // cap live hosts we port-scan (keeps the run bounded)
#define NS_BATCH          8       // concurrent non-blocking connects per select() round.
                                  // MUST stay under CONFIG_LWIP_MAX_SOCKETS (10) with headroom
                                  // for the STA/DHCP sockets — over it, socket() silently returns
                                  // -1 and those probes read as "closed" (false negatives).
#define NS_ALIVE_TO_MS    300     // per-round timeout for the liveness sweep
#define NS_PORT_TO_MS     400     // per-round timeout for the port scan

// Common TCP ports (nmap "fast scan" flavor).
static const uint16_t COMMON_PORTS[] = {
  21, 22, 23, 25, 53, 80, 110, 111, 135, 139, 143, 443,
  445, 554, 993, 995, 1723, 1883, 3306, 3389, 5900, 8080, 8443, 8888,
};
#define N_COMMON (sizeof(COMMON_PORTS) / sizeof(COMMON_PORTS[0]))

// Scan profile carried in CMD_NETSCAN_START's `a` operand (command_evt_t.a; 0 when the phone
// sends no operand or old firmware). Lets the app pick a Marauder-style preset without a new
// command op:  0 = FULL (COMMON_PORTS on gateway + /24 live hosts, the default),
//             -1 = PING (host discovery only — report which hosts are up, no port scan),
//             >0 = single TCP port sweep of that port across the /24 (SSH=22, HTTP=80, RDP=3389…).
//             -2 = ARP  (layer-2 host discovery — finds hosts that answer ARP but drop TCP).
#define NS_PROFILE_FULL   0
#define NS_PROFILE_PING  (-1)
#define NS_PROFILE_ARP   (-2)

// ---- state ------------------------------------------------------------------
typedef enum { NS_IDLE, NS_CONNECTING, NS_SCANNING } ns_state_t;
static volatile ns_state_t s_state = NS_IDLE;
static volatile int32_t    s_profile = NS_PROFILE_FULL;   // set from the START command's `a`

static QueueHandle_t s_sub;
static TaskHandle_t  s_task;      // bus loop (drains commands even while a scan runs)
static TaskHandle_t  s_worker;    // one-shot: runs a single scan so s_task can service STOP
static lease_id_t    s_lease = RADIO_LEASE_INVALID;
static esp_netif_t*  s_netif;

static volatile bool s_radio_sta;      // set by the slice cb: radio is in STA (promisc off)
static volatile bool s_got_ip;         // set by the IP event: DHCP bound
static volatile bool s_abort;          // CMD_NETSCAN_STOP
static esp_netif_ip_info_t s_ip;       // filled from the GOT_IP event

// strongest OPEN AP seen by wifi_enum, for auto-targeting (guarded by a spinlock-free
// single-writer: only the bus task touches it, only do_run reads a snapshot)
static char    s_open_ssid[33];
static int8_t  s_open_rssi = -128;

// counters (status())
static uint32_t s_runs, s_hosts_up, s_ports_open;
static char     s_last_ssid[33];
static char     s_last_ip[16];

// ---- events -----------------------------------------------------------------
static void on_ip(void*, esp_event_base_t, int32_t, void* data) {
  ip_event_got_ip_t* e = (ip_event_got_ip_t*)data;
  s_ip = e->ip_info;
  s_got_ip = true;
}
static void on_disc(void*, esp_event_base_t, int32_t, void*) {
  s_got_ip = false;               // link lost
  if (s_state != NS_IDLE) s_abort = true;   // mid-run disassoc (incl. attacker deauth): bail the
                                            // scan loops instead of grinding out the budget offline
}

// ---- radio slice: fires when the STA slice starts (promiscuous is off by now) ----
static void on_slice(radio_mode_t, uint8_t ch, uint32_t, void*) {
  s_radio_sta = true;
  if (ch == 0) return;               // pre-connect placeholder
}

// ---- non-blocking TCP-connect batch -----------------------------------------
// result per probe: 0 = no response (filtered/down), 1 = open (connected),
// 2 = refused (RST → host alive, port closed).
typedef struct { uint32_t ip_be; uint16_t port; uint8_t result; } probe_t;

static void probe_batch(probe_t* p, int n, int timeout_ms) {
  int fd[NS_BATCH];
  bool pending[NS_BATCH];
  for (int i = 0; i < n; i++) {
    p[i].result = 0;
    pending[i] = false;
    fd[i] = socket(AF_INET, SOCK_STREAM, 0);
    if (fd[i] < 0) continue;
    fcntl(fd[i], F_SETFL, fcntl(fd[i], F_GETFL, 0) | O_NONBLOCK);
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(p[i].port);
    a.sin_addr.s_addr = p[i].ip_be;
    int r = connect(fd[i], (struct sockaddr*)&a, sizeof(a));
    if (r == 0) { p[i].result = 1; close(fd[i]); fd[i] = -1; }        // instant connect
    else if (errno == EINPROGRESS) pending[i] = true;                 // normal path
    else if (errno == ECONNREFUSED) { p[i].result = 2; close(fd[i]); fd[i] = -1; }
    else { close(fd[i]); fd[i] = -1; }
  }

  int64_t deadline = (int64_t)millis() + timeout_ms;
  for (;;) {
    fd_set wset; FD_ZERO(&wset);
    int maxfd = -1, npend = 0;
    for (int i = 0; i < n; i++) {
      if (!pending[i]) continue;
      FD_SET(fd[i], &wset);
      if (fd[i] > maxfd) maxfd = fd[i];
      npend++;
    }
    int64_t remain = deadline - (int64_t)millis();
    if (npend == 0 || remain <= 0) break;
    struct timeval tv = { (time_t)(remain / 1000), (suseconds_t)((remain % 1000) * 1000) };
    int s = select(maxfd + 1, NULL, &wset, NULL, &tv);
    if (s <= 0) break;                                                // timeout or error
    for (int i = 0; i < n; i++) {
      if (!pending[i] || !FD_ISSET(fd[i], &wset)) continue;
      int err = 0; socklen_t len = sizeof(err);
      getsockopt(fd[i], SOL_SOCKET, SO_ERROR, &err, &len);
      p[i].result = (err == 0) ? 1 : (err == ECONNREFUSED ? 2 : 0);
      close(fd[i]); fd[i] = -1; pending[i] = false;
    }
  }
  for (int i = 0; i < n; i++) if (pending[i] && fd[i] >= 0) close(fd[i]);
}

// Announce a run transition to the phone (via ble_bridge, over TOPIC_STATUS). Counts are
// snapshots of the live per-run totals; ip is filled once DHCP has bound.
static void publish_status(uint8_t state, uint8_t reason, const char* ssid) {
  evt_t e = {}; e.topic = TOPIC_STATUS;
  netscan_status_t* s = &e.u.ns_status;
  s->state = state; s->reason = reason;
  s->hosts = (uint16_t)s_hosts_up; s->ports = (uint16_t)s_ports_open;
  if (s_got_ip) {
    uint32_t ip_h = ntohl(s_ip.ip.addr);
    s->ip[0] = ip_h >> 24; s->ip[1] = ip_h >> 16; s->ip[2] = ip_h >> 8; s->ip[3] = ip_h;
  }
  if (ssid) strncpy(s->ssid, ssid, 32);
  bus_publish(TOPIC_STATUS, &e);
}

static void publish_port(uint32_t ip_host, uint16_t port) {
  bee_observation_t o = {};
  o.kind = OBS_PORT;
  o.mac[0] = ip_host >> 24; o.mac[1] = ip_host >> 16;   // target IP in the addr field
  o.mac[2] = ip_host >> 8;  o.mac[3] = ip_host;
  o.ts_ms = millis();
  o.port.port = port;
  o.port.proto = 6;                                      // IPPROTO_TCP
  evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  s_ports_open++;
}

// "Host is up" marker for host-discovery (PING) profiles that scan no specific port. Rides the
// same OBS_PORT record the app already groups by host, with port 0 = "alive, no port" (the app
// renders it as an ALIVE chip). Bumps the host count, not the port count.
static void publish_alive(uint32_t ip_host) {
  bee_observation_t o = {};
  o.kind = OBS_PORT;
  o.mac[0] = ip_host >> 24; o.mac[1] = ip_host >> 16;
  o.mac[2] = ip_host >> 8;  o.mac[3] = ip_host;
  o.ts_ms = millis();
  o.port.port = 0;                                       // 0 = host alive, no specific port
  o.port.proto = 0;
  evt_t e = {}; e.topic = TOPIC_OBSERVATION; e.u.obs = o;
  bus_publish(TOPIC_OBSERVATION, &e);
  s_hosts_up++;
}

// Scan COMMON_PORTS on one host; publish opens. host_be is network-order.
static void scan_host_ports(uint32_t ip_host, uint32_t ip_be) {
  for (uint32_t base = 0; base < N_COMMON && !s_abort; base += NS_BATCH) {
    probe_t p[NS_BATCH];
    int n = 0;
    for (uint32_t k = base; k < N_COMMON && n < NS_BATCH; k++, n++) {
      p[n].ip_be = ip_be; p[n].port = COMMON_PORTS[k];
    }
    probe_batch(p, n, NS_PORT_TO_MS);
    for (int i = 0; i < n; i++) if (p[i].result == 1) publish_port(ip_host, p[i].port);
  }
}

// Single-port preset: probe one TCP `port` across the whole /24 and publish every host that has
// it open (an "HTTP scan" / "SSH scan" etc.). Bounded by budget; skips our own address.
static void sweep_single_port(uint32_t net_h, uint32_t bcast_h, uint32_t self_h,
                              int64_t budget, uint16_t port) {
  for (uint32_t h = net_h + 1; h < bcast_h && !s_abort && millis() < budget; h += NS_BATCH) {
    probe_t p[NS_BATCH]; int n = 0;
    for (uint32_t a = h; a < bcast_h && n < NS_BATCH; a++, n++) {
      p[n].ip_be = htonl(a); p[n].port = port;
    }
    probe_batch(p, n, NS_PORT_TO_MS);
    for (int i = 0; i < n; i++) {
      uint32_t a = ntohl(p[i].ip_be);
      if (p[i].result == 1 && a != self_h) { publish_port(a, port); s_hosts_up++; }
    }
  }
}

// PING preset: TCP host discovery across the /24. A host counts as up if it answers a SYN on a
// probe port at all — SYN-ACK (open) OR RST (refused = alive, port closed). Honest limitation:
// a host that silently drops the SYN is missed (that's why real L2 ARP discovery is worth
// adding later). Skips our own address.
static void ping_sweep(uint32_t net_h, uint32_t bcast_h, uint32_t self_h, int64_t budget) {
  for (uint32_t h = net_h + 1; h < bcast_h && !s_abort && millis() < budget; h += NS_BATCH) {
    probe_t p[NS_BATCH]; int n = 0;
    for (uint32_t a = h; a < bcast_h && n < NS_BATCH; a++, n++) {
      p[n].ip_be = htonl(a); p[n].port = 80;            // 80: open or RST both prove the host is up
    }
    probe_batch(p, n, NS_ALIVE_TO_MS);
    for (int i = 0; i < n; i++) {
      uint32_t a = ntohl(p[i].ip_be);
      if (p[i].result != 0 && a != self_h) publish_alive(a);
    }
  }
}

// ---- ARP (layer-2) host discovery -------------------------------------------
// Real ARP sweep: "who has <ip>?" for every address on the /24, then read back the lwIP ARP
// table. This finds hosts that answer ARP at L2 even when they drop every TCP SYN (silent,
// firewalled boxes the TCP ping misses) — the reason ARP scan earns its place.
//
// Two constraints shape this: lwIP's ARP table holds only ARP_TABLE_SIZE (10) entries, and this
// build has TCPIP core-locking OFF — so etharp_* MUST be touched only from the tcpip thread (via
// esp_netif_tcpip_exec), and we work in table-sized batches: request a batch, let replies settle,
// read the table, repeat. Only STABLE (answered) entries come back. Note: the host's real MAC is
// logged to serial but not yet shipped to the phone (OBS_PORT carries the IP in its addr field);
// a host+MAC/vendor record is a clean follow-up.
#define NS_ARP_BATCH   8                         // <= ARP_TABLE_SIZE, leaving slack for the gw
#define NS_ARP_WAIT_MS 250                       // settle time for replies before reading

typedef struct {
  struct netif* nif;
  int      op;                                   // 0 = fire request batch, 1 = read table
  uint32_t req[NS_ARP_BATCH]; int req_n;         // host-order IPs to query (op 0)
  uint32_t got_ip[ARP_TABLE_SIZE]; int got_n;    // resolved hosts, host-order (op 1)
  uint8_t  got_mac[ARP_TABLE_SIZE][6];
} arp_ctx_t;

// Runs IN the tcpip thread (thread-safe access to etharp_*). Keep it short.
static esp_err_t arp_tcpip_cb(void* v) {
  arp_ctx_t* c = (arp_ctx_t*)v;
  if (c->op == 0) {
    etharp_cleanup_netif(c->nif);                // clear so this batch owns the 10 slots
    for (int i = 0; i < c->req_n; i++) {
      ip4_addr_t ip; ip4_addr_set_u32(&ip, lwip_htonl(c->req[i]));
      etharp_request(c->nif, &ip);
    }
  } else {
    c->got_n = 0;
    for (size_t i = 0; i < ARP_TABLE_SIZE; i++) {
      ip4_addr_t* ip; struct netif* n; struct eth_addr* mac;
      if (etharp_get_entry(i, &ip, &n, &mac) && n == c->nif) {   // stable entries only
        c->got_ip[c->got_n] = lwip_ntohl(ip4_addr_get_u32(ip));
        memcpy(c->got_mac[c->got_n], mac->addr, 6);
        c->got_n++;
      }
    }
  }
  return ESP_OK;
}

static void arp_sweep(struct netif* nif, uint32_t net_h, uint32_t bcast_h,
                      uint32_t self_h, int64_t budget) {
  if (!nif) { ESP_LOGW(TAG, "arp: no lwIP netif"); return; }
  static arp_ctx_t c;                            // static: keep this off the worker stack
  static uint8_t seen[NETSCAN_MAX_HOSTS / 8];    // dedup by (ip - net_h), one bit per host
  memset(seen, 0, sizeof(seen));
  c.nif = nif;
  for (uint32_t h = net_h + 1; h < bcast_h && !s_abort && millis() < budget; ) {
    c.op = 0; c.req_n = 0;
    for (; h < bcast_h && c.req_n < NS_ARP_BATCH; h++) {
      if (h != self_h) c.req[c.req_n++] = h;
    }
    if (c.req_n == 0) break;
    esp_netif_tcpip_exec(arp_tcpip_cb, &c);      // fire the who-has batch (tcpip thread)
    vTaskDelay(pdMS_TO_TICKS(NS_ARP_WAIT_MS));    // let replies land
    c.op = 1;
    esp_netif_tcpip_exec(arp_tcpip_cb, &c);      // read the table
    for (int i = 0; i < c.got_n; i++) {
      uint32_t a = c.got_ip[i];
      if (a <= net_h || a >= bcast_h || a == self_h) continue;
      uint32_t off = a - net_h;
      if (off >= NETSCAN_MAX_HOSTS || (seen[off >> 3] & (1 << (off & 7)))) continue;
      seen[off >> 3] |= (1 << (off & 7));
      const uint8_t* m = c.got_mac[i];
      ESP_LOGI(TAG, "arp: %u.%u.%u.%u is-at %02x:%02x:%02x:%02x:%02x:%02x",
               (a >> 24) & 0xff, (a >> 16) & 0xff, (a >> 8) & 0xff, a & 0xff,
               m[0], m[1], m[2], m[3], m[4], m[5]);
      publish_alive(a);                          // report the live host (MAC logged; see note)
    }
  }
}

// ---- the run ----------------------------------------------------------------
static bool resolve_target(char* ssid, char* pass) {
#if defined(NETSCAN_BENCH_SSID)
  strncpy(ssid, NETSCAN_BENCH_SSID, 32);
  strncpy(pass, NETSCAN_BENCH_PASS, 63);
  return true;
#endif
  // 1) Explicit target the operator picked in the app (network + key, delivered over BLE
  //    into the RAM-only target store). A deliberate operator choice, so it bypasses the
  //    OPEN-ONLY rail — that rail only ever governs AUTO-targeting.
  if (netscan_target_get(ssid, 33, pass, 64)) return true;
  // 2) Auto: the strongest OPEN AP wifi_enum has seen. OPEN-ONLY is a safety rail: we never
  //    auto-join an encrypted network (we have no key for it anyway).
  if (config_get_bool(CFG_NETSCAN_OPEN_ONLY, true) && s_open_ssid[0]) {
    strncpy(ssid, s_open_ssid, 32); pass[0] = 0;
    return true;
  }
  return false;
}

static void cleanup(void) {
  esp_wifi_disconnect();
  if (s_lease != RADIO_LEASE_INVALID) { radio_release(s_lease); s_lease = RADIO_LEASE_INVALID; }
  s_radio_sta = false; s_got_ip = false;
  s_state = NS_IDLE;
}

static void do_run(void) {
  if (!config_get_bool(CFG_NETSCAN_ENABLED, false)) {
    ESP_LOGW(TAG, "REFUSED: netscan_en is OFF");
    publish_status(NS_ST_FAILED, NS_REASON_DISABLED, nullptr);
    return;
  }
  if (s_state != NS_IDLE) { ESP_LOGW(TAG, "busy (state %d)", s_state); return; }

  char ssid[33] = {}, pass[64] = {};
  s_hosts_up = 0; s_ports_open = 0;             // per-run counts (also what status() reports)
  if (!resolve_target(ssid, pass)) {
    ESP_LOGW(TAG, "no target (no open AP / no creds)");
    publish_status(NS_ST_FAILED, NS_REASON_NO_TARGET, nullptr);
    return;
  }
  s_runs++; s_abort = false;
  strncpy(s_last_ssid, ssid, 32);
  ESP_LOGI(TAG, "target '%s' (%s)", ssid, pass[0] ? "wpa2" : "open");
  publish_status(NS_ST_CONNECTING, NS_REASON_NONE, ssid);

  // 1) program the STA config, then take the radio. The connect itself waits until the
  // radio is actually in STA (promiscuous off) — the slice cb signals that.
  wifi_config_t wc = {};
  strncpy((char*)wc.sta.ssid, ssid, sizeof(wc.sta.ssid) - 1);
  strncpy((char*)wc.sta.password, pass, sizeof(wc.sta.password) - 1);
  wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) {
    ESP_LOGE(TAG, "set_config failed");
    publish_status(NS_ST_FAILED, NS_REASON_NO_STA, ssid);
    return;
  }

  s_state = NS_CONNECTING; s_radio_sta = false; s_got_ip = false;
  s_lease = radio_request(RADIO_WIFI_STA, 0, 0, NS_PRIO, on_slice, nullptr);
  if (s_lease == RADIO_LEASE_INVALID) {
    ESP_LOGE(TAG, "no lease"); s_state = NS_IDLE;
    publish_status(NS_ST_FAILED, NS_REASON_NO_LEASE, ssid);
    return;
  }

  int64_t t0 = millis();
  while (!s_radio_sta && millis() - t0 < 3000) vTaskDelay(pdMS_TO_TICKS(20));
  if (!s_radio_sta) {
    ESP_LOGE(TAG, "radio never reached STA"); cleanup();
    publish_status(NS_ST_FAILED, NS_REASON_NO_STA, ssid);
    return;
  }

  esp_wifi_connect();
  while (!s_got_ip && !s_abort && millis() - t0 < NS_CONNECT_MS) vTaskDelay(pdMS_TO_TICKS(50));
  if (!s_got_ip) {
    ESP_LOGW(TAG, "no IP (assoc/DHCP timeout)");
    publish_status(NS_ST_FAILED, s_abort ? NS_REASON_ABORTED : NS_REASON_JOIN, ssid);
    cleanup(); return;
  }

  uint32_t ip_h   = ntohl(s_ip.ip.addr);
  uint32_t mask_h = ntohl(s_ip.netmask.addr);
  uint32_t gw_h   = ntohl(s_ip.gw.addr);
  snprintf(s_last_ip, sizeof(s_last_ip), "%u.%u.%u.%u",
           (ip_h >> 24) & 0xff, (ip_h >> 16) & 0xff, (ip_h >> 8) & 0xff, ip_h & 0xff);
  // Report the real AP channel now that we're associated (for radio_current / telemetry).
  wifi_ap_record_t ap; if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) radio_lease_set_channel(s_lease, ap.primary);
  ESP_LOGI(TAG, "connected ip=%s gw=%u.%u.%u.%u mask=/%d", s_last_ip,
           (gw_h >> 24) & 0xff, (gw_h >> 16) & 0xff, (gw_h >> 8) & 0xff, gw_h & 0xff,
           __builtin_popcount(mask_h));

  // 2) scan. The profile (from the START command) picks what we do on the joined network.
  s_state = NS_SCANNING;
  publish_status(NS_ST_SCANNING, NS_REASON_NONE, ssid);
  int64_t budget = t0 + NETSCAN_BUDGET_MS;
  s_hosts_up = 0;

  const int32_t prof = s_profile;
  uint32_t net_h = ip_h & mask_h, bcast_h = net_h | ~mask_h;
  uint32_t hostspan = ~mask_h;                            // e.g. 0xFF for a /24
  const bool sweepable = (hostspan >= 1 && hostspan <= NETSCAN_MAX_HOSTS);

  if (prof > 0) {                                        // ---- single-port preset (HTTP/SSH/…)
    ESP_LOGI(TAG, "profile: single port %d", (int)prof);
    if (sweepable) sweep_single_port(net_h, bcast_h, ip_h, budget, (uint16_t)prof);
    else {                                               // subnet too big to sweep — just the gw
      probe_t g = { htonl(gw_h), (uint16_t)prof, 0 };
      probe_batch(&g, 1, NS_PORT_TO_MS);
      if (g.result == 1) { publish_port(gw_h, (uint16_t)prof); s_hosts_up++; }
    }
  } else if (prof == NS_PROFILE_PING) {                  // ---- host discovery only
    ESP_LOGI(TAG, "profile: ping / host discovery");
    if (sweepable) ping_sweep(net_h, bcast_h, ip_h, budget);
    else publish_alive(gw_h);                            // can't sweep — at least the gateway is up
  } else if (prof == NS_PROFILE_ARP) {                   // ---- layer-2 host discovery
    ESP_LOGI(TAG, "profile: arp / L2 host discovery");
    if (sweepable) arp_sweep((struct netif*)esp_netif_get_netif_impl(s_netif),
                             net_h, bcast_h, ip_h, budget);
    else publish_alive(gw_h);
  } else {                                               // ---- FULL (default)
    scan_host_ports(gw_h, htonl(gw_h));
    s_hosts_up++;
    if (sweepable) {
      // Liveness sweep: probe port 80 across the subnet; RST or SYN-ACK = host alive. Collect
      // live hosts (minus us and the gateway, already scanned), then port-scan each.
      uint32_t live[NS_ALIVE_CAP]; int nlive = 0;
      for (uint32_t h = net_h + 1; h < bcast_h && !s_abort && millis() < budget; h += NS_BATCH) {
        probe_t p[NS_BATCH]; int n = 0;
        for (uint32_t a = h; a < bcast_h && n < NS_BATCH; a++, n++) {
          p[n].ip_be = htonl(a); p[n].port = 80;
        }
        probe_batch(p, n, NS_ALIVE_TO_MS);
        for (int i = 0; i < n && nlive < NS_ALIVE_CAP; i++) {
          uint32_t a = ntohl(p[i].ip_be);
          if (p[i].result && a != ip_h && a != gw_h) live[nlive++] = a;
        }
      }
      for (int i = 0; i < nlive && !s_abort && millis() < budget; i++) {
        scan_host_ports(live[i], htonl(live[i]));
        s_hosts_up++;
      }
    }
  }

  ESP_LOGI(TAG, "scan done: %u host(s) up, %u open port(s)", s_hosts_up, s_ports_open);
  publish_status(NS_ST_DONE, s_abort ? NS_REASON_ABORTED : NS_REASON_NONE, ssid);
  cleanup();
}

// A scan runs on its own short-lived task, NOT inline on the bus loop — otherwise the bus
// task blocks in do_run for the whole budget and a queued CMD_NETSCAN_STOP is never seen
// until the run already ended. With the worker, s_task keeps draining and STOP flips s_abort.
static void ns_worker(void*) {
  do_run();
  s_worker = nullptr;
  vTaskDelete(NULL);
}
static void start_scan(void) {
  if (s_state != NS_IDLE || s_worker) { ESP_LOGW(TAG, "busy — ignoring START"); return; }
  xTaskCreatePinnedToCore(ns_worker, "ns_run", 6144, NULL, 5, &s_worker, 1);
}

// ---- bus task ---------------------------------------------------------------
static void netscan_task(void*) {
#if defined(NETSCAN_BENCH_SSID)
  vTaskDelay(pdMS_TO_TICKS(8000));
  config_set_bool(CFG_NETSCAN_ENABLED, true);            // bench forces the opt-in
  start_scan();
#endif
  for (;;) {
    evt_t e;
    if (xQueueReceive(s_sub, &e, portMAX_DELAY) != pdTRUE) continue;
    if (e.topic & TOPIC_OBSERVATION) {
      // Track the strongest OPEN AP for auto-targeting.
      const bee_observation_t* o = &e.u.obs;
      if (o->kind == OBS_WIFI_AP && !(o->flags & (OBSF_ENCRYPTED | OBSF_HIDDEN))
          && o->wifi_ap.ssid[0] && o->rssi > s_open_rssi) {
        s_open_rssi = o->rssi; strncpy(s_open_ssid, o->wifi_ap.ssid, 32); s_open_ssid[32] = 0;
      }
    } else if (e.topic & TOPIC_COMMAND) {
      if (e.u.command.op == CMD_NETSCAN_START) {
        s_profile = e.u.command.a;                        // 0=full, >0=single port, -1=ping
        start_scan();
      } else if (e.u.command.op == CMD_NETSCAN_STOP) s_abort = true;
    }
  }
}

// ---- module vtable ----------------------------------------------------------
static bool netscan_init(void) {
  s_sub = bus_subscribe(TOPIC_COMMAND | TOPIC_OBSERVATION, 16);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  s_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");   // created by the radio manager
  if (!s_netif) { ESP_LOGE(TAG, "no STA netif"); return false; }
  esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, nullptr, nullptr);
  esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_disc, nullptr, nullptr);
  return true;
}

static void netscan_start(void) {
  xTaskCreatePinnedToCore(netscan_task, "netscan", 6144, NULL, 5, &s_task, 1);
  ESP_LOGI(TAG, "ready (opt-in; gate=netscan_en, cmd=CMD_NETSCAN_START)");
}

static void netscan_stop(void) {
  s_abort = true;
  if (s_worker) { vTaskDelete(s_worker); s_worker = nullptr; }
  cleanup();
  if (s_task) { vTaskDelete(s_task); s_task = nullptr; }
}

static cJSON* netscan_status(void) {
  static const char* NAMES[] = { "idle", "connecting", "scanning" };
  cJSON* j = cJSON_CreateObject();
  cJSON_AddStringToObject(j, "st",    NAMES[s_state]);
  cJSON_AddNumberToObject(j, "runs",  s_runs);
  cJSON_AddStringToObject(j, "ssid",  s_last_ssid);
  cJSON_AddStringToObject(j, "ip",    s_last_ip);
  cJSON_AddNumberToObject(j, "hosts", s_hosts_up);
  cJSON_AddNumberToObject(j, "ports", s_ports_open);
  return j;
}

extern const bee_module_t mod_netscan;
const bee_module_t mod_netscan = {
  "netscan",
  CAP_RADIO_WIFI,
  netscan_init, netscan_start, netscan_stop, nullptr, netscan_status,
};
