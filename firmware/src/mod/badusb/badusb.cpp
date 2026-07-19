// mod/badusb — DuckyScript HID keystroke injection (ARCHITECTURE §2.13, CLAUDE.md v1.0).
// The second WEAPON-SHAPED feature (after deauth), shipped DISABLED behind the same hard
// ethics gate. Keystroke injection into arbitrary venue machines is exactly what the Goons
// shut down — this is a proof-of-concept control, never an auto-firing tool.
//
//   * HARD ARM GATE: refuses to inject unless CFG_BADUSB_ARMED == true. Per-session, defaults
//     false, same ethics model as deauth.test_mode — NEVER weaken it. Not flippable over BLE
//     (ble_bridge denylist): arming is out-of-band, only the RUN order rides BLE ("fire from
//     your pocket" while plugged into a target you own/consent to test).
//   * USB IS MODAL (§2.13): HID and the CDC console are mutually-exclusive USB roles. HID needs
//     a TinyUSB/OTG build — the default firmware is hardware-CDC (console + PCAP). Real
//     injection lives behind BEE_BADUSB_HID (activates only when CFG_USB_MODE==hid), but that
//     env is DEFERRED to v1.1: enabling TinyUSB under this dual arduino+espidf / IDF 4.4 build
//     needs sdkconfig work, not just Arduino flags (see platformio.ini). Until then EVERY build
//     ships this module as the audited DRY-RUN engine — it parses DuckyScript and logs the
//     keystrokes it WOULD send, so the engine is testable everywhere and no CDC unit can inject.
//   * AUDITED: every run self-logs (payload name, line count, armed/dry-run) as a WARN line.
//
// Payload source: a compiled-in benign default (types a banner — opens/destroys nothing) plus
// an optional bench payload. NOTE (drift vs §2.13): scripts were speced to live in LittleFS,
// but arduino-esp32's LittleFS doesn't link under our IDF 4.4 sdkconfig (§2.10) — BLE payload
// push into a RAM buffer is the MVP path; LittleFS-backed /ducky/*.txt is deferred.
//
// No radio, no bus producers beyond status. Delete this file + its registry line (and the HID
// env) and keystroke injection is physically gone; nothing else references USB HID.
#include <Arduino.h>
#include <string.h>
#include <ctype.h>
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"

#if defined(BEE_BADUSB_HID)
#include "USB.h"
#include "USBHIDKeyboard.h"
static USBHIDKeyboard s_kbd;
#endif

// ---- BENCH ONLY: auto-run the default payload a few seconds after boot (dry-run unless this
// is a HID build with usb.mode=hid) to prove the parser without a phone. Leave commented out
// in shipped builds. Forces the arm gate for the harness, exactly like deauth's bench.
// #define BEE_BADUSB_BENCH 1

static const char* TAG = "badusb";

// ---- tunables ---------------------------------------------------------------
#define BADUSB_MAX_SCRIPT   2048    // RAM payload buffer (BLE-push or compiled default)
#define BADUSB_DEFAULT_GAP  5       // ms between keystrokes (host HID debounce headroom)
#define BADUSB_MAX_LINES    256     // refuse absurd scripts (bounded run)

// Benign default payload: types a banner into whatever has focus. Opens no shell, runs no
// command — a keystroke-path proof only. Real payloads are pushed over BLE onto a target
// you own. (\n separates DuckyScript lines.)
static const char* DEFAULT_PAYLOAD =
  "REM PROJECT BEE badusb proof-of-concept\n"
  "DEFAULT_DELAY 40\n"
  "DELAY 500\n"
  "STRING BEE badusb PoC :: keystrokes injected\n"
  "ENTER\n";

// ---- state ------------------------------------------------------------------
static QueueHandle_t s_sub;
static TaskHandle_t  s_task;      // bus loop (keeps draining so STOP is seen mid-run)
static TaskHandle_t  s_worker;    // one-shot: runs a single payload
static char          s_script[BADUSB_MAX_SCRIPT];
static const char*   s_payload_name = "default";
static volatile bool s_running;
static volatile bool s_abort;

// counters (status())
static uint32_t s_runs, s_refused, s_lines_run, s_keys;

static bool armed(void) { return config_get_bool(CFG_BADUSB_ARMED, false); }  // hard ethics gate

// True only when this build + role can actually drive HID lines onto the wire.
static bool hid_live(void) {
#if defined(BEE_BADUSB_HID)
  return config_get_u32(CFG_USB_MODE, 0) == 1;   // usb.mode == hid
#else
  return false;                                  // CDC build: dry-run only
#endif
}

// ---- HID backend (compiled only in the OTG build; no-ops as dry-run logging otherwise) ----
// A DuckyScript key name → HID usage. Returns 0 for unknown (caller logs/skips).
#if defined(BEE_BADUSB_HID)
static uint8_t key_for(const char* name) {
  if (!strcasecmp(name, "ENTER") || !strcasecmp(name, "RETURN")) return KEY_RETURN;
  if (!strcasecmp(name, "TAB"))                                  return KEY_TAB;
  if (!strcasecmp(name, "SPACE"))                                return ' ';
  if (!strcasecmp(name, "ESC") || !strcasecmp(name, "ESCAPE"))   return KEY_ESC;
  if (!strcasecmp(name, "DELETE") || !strcasecmp(name, "DEL"))   return KEY_DELETE;
  if (!strcasecmp(name, "BACKSPACE"))                            return KEY_BACKSPACE;
  if (!strcasecmp(name, "UP") || !strcasecmp(name, "UPARROW"))   return KEY_UP_ARROW;
  if (!strcasecmp(name, "DOWN") || !strcasecmp(name, "DOWNARROW"))   return KEY_DOWN_ARROW;
  if (!strcasecmp(name, "LEFT") || !strcasecmp(name, "LEFTARROW"))   return KEY_LEFT_ARROW;
  if (!strcasecmp(name, "RIGHT") || !strcasecmp(name, "RIGHTARROW")) return KEY_RIGHT_ARROW;
  if (!strcasecmp(name, "HOME"))                                 return KEY_HOME;
  if (!strcasecmp(name, "END"))                                  return KEY_END;
  if (name[0] && !name[1]) return (uint8_t)tolower(name[0]);     // single printable char
  return 0;
}
static uint8_t mod_for(const char* name) {
  if (!strcasecmp(name, "GUI") || !strcasecmp(name, "WINDOWS") || !strcasecmp(name, "WIN"))
    return KEY_LEFT_GUI;
  if (!strcasecmp(name, "CTRL") || !strcasecmp(name, "CONTROL")) return KEY_LEFT_CTRL;
  if (!strcasecmp(name, "ALT"))                                  return KEY_LEFT_ALT;
  if (!strcasecmp(name, "SHIFT"))                                return KEY_LEFT_SHIFT;
  return 0;
}
#endif

static void hid_string(const char* s) {
  s_keys += strlen(s);
#if defined(BEE_BADUSB_HID)
  if (hid_live()) { for (const char* p = s; *p && !s_abort; p++) { s_kbd.write((uint8_t)*p); delay(BADUSB_DEFAULT_GAP); } return; }
#endif
  ESP_LOGW(TAG, "[dry-run] STRING \"%s\"", s);
}

// Press a combo: a line of modifier words + an optional final key (e.g. "CTRL ALT DELETE",
// "GUI r"). tokens[0..n). Pure dry-run logging when HID isn't live.
static void hid_combo(char tokens[][16], int n) {
  s_keys++;
#if defined(BEE_BADUSB_HID)
  if (hid_live()) {
    uint8_t held[8]; int nh = 0; uint8_t final_key = 0;
    for (int i = 0; i < n; i++) {
      uint8_t m = mod_for(tokens[i]);
      if (m && nh < 8) { held[nh++] = m; s_kbd.press(m); }
      else final_key = key_for(tokens[i]);   // last non-modifier wins
    }
    if (final_key) s_kbd.press(final_key);
    delay(BADUSB_DEFAULT_GAP * 2);
    s_kbd.releaseAll();
    return;
  }
#endif
  char joined[128] = {0};
  for (int i = 0; i < n; i++) { strncat(joined, tokens[i], sizeof(joined) - strlen(joined) - 2); strncat(joined, " ", 2); }
  ESP_LOGW(TAG, "[dry-run] KEY %s", joined);
}

// ---- DuckyScript parser -----------------------------------------------------
// Supported: REM, DELAY, DEFAULT_DELAY/DEFAULTDELAY, STRING, STRINGLN, ENTER/RETURN, and
// modifier combos (GUI/CTRL/ALT/SHIFT [+ key]) plus bare named keys (TAB, ESC, arrows...).
static void run_script(const char* script) {
  s_running = true; s_abort = false; s_runs++; s_lines_run = 0;
  uint32_t default_delay = BADUSB_DEFAULT_GAP;

  const char* p = script;
  int lines = 0;
  while (*p && !s_abort && lines < BADUSB_MAX_LINES) {
    // pull one line
    char line[256]; int li = 0;
    while (*p && *p != '\n' && li < (int)sizeof(line) - 1) line[li++] = *p++;
    line[li] = 0;
    if (*p == '\n') p++;
    lines++;

    // trim leading space
    char* t = line; while (*t == ' ' || *t == '\t' || *t == '\r') t++;
    if (!*t) continue;

    // first token
    char cmd[16]; int ci = 0;
    while (t[ci] && t[ci] != ' ' && ci < (int)sizeof(cmd) - 1) { cmd[ci] = t[ci]; ci++; }
    cmd[ci] = 0;
    const char* rest = t[ci] ? t + ci + 1 : t + ci;   // arg text after the command

    if (!strcasecmp(cmd, "REM")) {
      continue;                                        // comment
    } else if (!strcasecmp(cmd, "DELAY")) {
      uint32_t ms = (uint32_t)atoi(rest);
      while (ms > 0 && !s_abort) { uint32_t step = ms > 50 ? 50 : ms; delay(step); ms -= step; }
    } else if (!strcasecmp(cmd, "DEFAULT_DELAY") || !strcasecmp(cmd, "DEFAULTDELAY")) {
      default_delay = (uint32_t)atoi(rest);
    } else if (!strcasecmp(cmd, "STRING")) {
      hid_string(rest);
    } else if (!strcasecmp(cmd, "STRINGLN")) {
      hid_string(rest);
      char en[][16] = { "ENTER" }; hid_combo(en, 1);
    } else {
      // Everything else is a key or modifier combo: re-tokenize the whole line.
      char toks[8][16]; int nt = 0;
      const char* q = t;
      while (*q && nt < 8) {
        while (*q == ' ' || *q == '\t') q++;
        int k = 0; while (*q && *q != ' ' && *q != '\t' && *q != '\r' && k < 15) toks[nt][k++] = *q++;
        toks[nt][k] = 0;
        if (k) nt++;
      }
      if (nt) hid_combo(toks, nt);
    }
    s_lines_run++;
    if (default_delay && !s_abort) delay(default_delay);
  }
#if defined(BEE_BADUSB_HID)
  if (hid_live()) s_kbd.releaseAll();   // never leave a modifier latched on the host (abort mid-combo)
#endif
  s_running = false;
}

// ---- gate + drive one run ---------------------------------------------------
static void do_run(void) {
  if (s_running) { ESP_LOGW(TAG, "busy — a payload is already running"); return; }
  if (!armed()) {
    s_refused++;
    ESP_LOGW(TAG, "REFUSED: badusb_arm is OFF (ethics gate)");
    return;
  }
  // AUDIT LINE — every run is logged, with the actual delivery mode.
  ESP_LOGW(TAG, "RUN payload='%s' mode=%s armed=1", s_payload_name,
           hid_live() ? "HID(live)" : "dry-run");
  run_script(s_script);
  ESP_LOGW(TAG, "RUN done: %u line(s), %u keystroke(s)", s_lines_run, s_keys);
}

// A payload runs on its own short-lived task, NOT inline on the bus loop — otherwise the bus
// task blocks in do_run for the whole payload and a queued CMD_BADUSB_STOP is never seen until
// it already finished. With the worker, s_task keeps draining and STOP flips s_abort mid-run.
static void run_worker(void*) {
  do_run();
  s_worker = nullptr;
  vTaskDelete(NULL);
}
static void start_run(void) {
  if (s_running || s_worker) { ESP_LOGW(TAG, "busy — a payload is already running"); return; }
  xTaskCreatePinnedToCore(run_worker, "ub_run", 4096, NULL, 4, &s_worker, 1);
}

// ---- bus task ---------------------------------------------------------------
static void badusb_task(void*) {
#ifdef BEE_BADUSB_BENCH
  vTaskDelay(pdMS_TO_TICKS(7000));
  config_set_bool(CFG_BADUSB_ARMED, true);              // bench forces the arm gate (dev only)
  start_run();
#endif
  for (;;) {
    evt_t e;
    if (xQueueReceive(s_sub, &e, portMAX_DELAY) != pdTRUE) continue;
    if (!(e.topic & TOPIC_COMMAND)) continue;
    if (e.u.command.op == CMD_BADUSB_RUN)  start_run();
    else if (e.u.command.op == CMD_BADUSB_STOP) s_abort = true;
  }
}

// ---- module vtable ----------------------------------------------------------
static bool badusb_init(void) {
  s_sub = bus_subscribe(TOPIC_COMMAND, 8);
  if (!s_sub) { ESP_LOGE(TAG, "bus_subscribe failed"); return false; }
  // PER-SESSION arm gate: a weapon must NEVER survive a power-cycle. Clear any armed flag
  // left in NVS (bench build, a unit armed on the desk then handed out) so every boot starts
  // disarmed. Only write when actually set, to spare flash.
  if (config_get_bool(CFG_BADUSB_ARMED, false)) config_set_bool(CFG_BADUSB_ARMED, false);
  strncpy(s_script, DEFAULT_PAYLOAD, sizeof(s_script) - 1);
  s_script[sizeof(s_script) - 1] = 0;
  return true;
}

static void badusb_start(void) {
#if defined(BEE_BADUSB_HID)
  if (config_get_u32(CFG_USB_MODE, 0) == 1) { s_kbd.begin(); USB.begin(); }  // claim USB as HID
#endif
  xTaskCreatePinnedToCore(badusb_task, "badusb", 4096, NULL, 4, &s_task, 1);
  ESP_LOGI(TAG, "ready (disabled; gate=badusb_arm, backend=%s)",
           hid_live() ? "HID" : "dry-run");
}

static void badusb_stop(void) {
  s_abort = true;
  // Let an in-flight run unwind (release any held keys, exit the loop) before tearing the
  // worker down — deleting mid-combo in a HID build would strand modifiers on the target.
  for (int i = 0; i < 50 && s_running; i++) vTaskDelay(pdMS_TO_TICKS(10));
  if (s_worker) { vTaskDelete(s_worker); s_worker = nullptr; }
  if (s_task)   { vTaskDelete(s_task);   s_task = nullptr; }
}

static cJSON* badusb_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j,   "armed", armed());
  cJSON_AddBoolToObject(j,   "hid",   hid_live());       // false = dry-run build/role
  cJSON_AddBoolToObject(j,   "run",   s_running);
  cJSON_AddNumberToObject(j, "runs",  s_runs);
  cJSON_AddNumberToObject(j, "refus", s_refused);        // blocked by ethics gate
  cJSON_AddNumberToObject(j, "keys",  s_keys);           // keystrokes emitted/logged
  return j;
}

extern const bee_module_t mod_badusb;
const bee_module_t mod_badusb = {
  "badusb",
  CAP_USES_USB,
  badusb_init, badusb_start, badusb_stop, nullptr, badusb_status,
};
