// mod_idf/badusb_idf — DuckyScript HID injection, pure-IDF fork of mod/badusb (ARCHITECTURE
// §2.13). SAME ethics model, arm gate, audit trail, DuckyScript grammar, task structure and
// status() as the dual-stack module — byte-for-byte behaviour. The ONLY difference is the HID
// backend: where the dual-stack build linked Arduino's USBHIDKeyboard (and could only ever
// dry-run, because arduino-esp32's TinyUSB collided with esp_tinyusb at link — the reason this
// fork exists), this drives real reports through mod_idf/hid_usb (esp_tinyusb). So on a pure-IDF
// BEE the SAME image does esp_wifi recon + NimBLE + ESP-NOW *and* types as a USB keyboard.
//
//   * HARD ARM GATE (unchanged): refuses to inject unless CFG_BADUSB_ARMED == true. Per-session,
//     defaults false, NOT flippable over BLE (ble_bridge denylist) — arming is out-of-band; only
//     the RUN order rides BLE. Cleared every boot: a weapon must never survive a power-cycle.
//   * USB IS MODAL (§2.13): bringing up HID claims the USB PHY (GPIO19/20) away from the
//     USB-Serial-JTAG console. We only init TinyUSB when the operator has locally selected
//     usb.mode==hid (CFG_USB_MODE, a gated key). Otherwise this stays a dry-run engine exactly
//     like the CDC build — parses + logs the keystrokes it WOULD send, injects nothing.
//   * AUDITED: every run self-logs (payload name, line count, armed + delivery mode) as WARN.
#include <Arduino.h>            // shim: delay(), millis() — same primitives the shared module uses
#include <string.h>
#include <ctype.h>
#include "esp_log.h"
#include "core/module.h"
#include "core/bus.h"
#include "core/config.h"
#include "mod_idf/hid_usb.h"
#include "class/hid/hid.h"      // HID_KEY_*, KEYBOARD_MODIFIER_*

static const char* TAG = "badusb";

// ---- tunables (identical to the shared module) ------------------------------
#define BADUSB_MAX_SCRIPT   2048
#define BADUSB_DEFAULT_GAP  5
#define BADUSB_MAX_LINES    256

static const char* DEFAULT_PAYLOAD =
  "REM PROJECT BEE badusb proof-of-concept\n"
  "DEFAULT_DELAY 40\n"
  "DELAY 500\n"
  "STRING BEE badusb PoC :: keystrokes injected\n"
  "ENTER\n";

// ---- state ------------------------------------------------------------------
static QueueHandle_t s_sub;
static TaskHandle_t  s_task;
static TaskHandle_t  s_worker;
static char          s_script[BADUSB_MAX_SCRIPT];
static const char*   s_payload_name = "default";
static volatile bool s_running;
static volatile bool s_abort;
static uint32_t s_runs, s_refused, s_lines_run, s_keys;

static bool armed(void) { return config_get_bool(CFG_BADUSB_ARMED, false); }  // hard ethics gate

// True only when this build + role can actually drive HID lines onto the wire. In the fork the
// backend is ALWAYS compiled; the gate is purely the locally-selected usb.mode (which also
// decided whether badusb_start() claimed the USB PHY for TinyUSB).
static bool hid_live(void) { return config_get_u32(CFG_USB_MODE, 0) == 1; }

// ---- DuckyScript key name → HID usage (esp_tinyusb HID_KEY_*) ----------------
// Returns 0 for unknown (caller logs/skips); *mod stays 0 for a plain key.
static uint8_t key_for(const char* name, uint8_t* mod) {
  *mod = 0;
  if (!strcasecmp(name, "ENTER") || !strcasecmp(name, "RETURN")) return HID_KEY_ENTER;
  if (!strcasecmp(name, "TAB"))                                  return HID_KEY_TAB;
  if (!strcasecmp(name, "SPACE"))                                return HID_KEY_SPACE;
  if (!strcasecmp(name, "ESC") || !strcasecmp(name, "ESCAPE"))   return HID_KEY_ESCAPE;
  if (!strcasecmp(name, "DELETE") || !strcasecmp(name, "DEL"))   return HID_KEY_DELETE;
  if (!strcasecmp(name, "BACKSPACE"))                            return HID_KEY_BACKSPACE;
  if (!strcasecmp(name, "UP") || !strcasecmp(name, "UPARROW"))   return HID_KEY_ARROW_UP;
  if (!strcasecmp(name, "DOWN") || !strcasecmp(name, "DOWNARROW"))   return HID_KEY_ARROW_DOWN;
  if (!strcasecmp(name, "LEFT") || !strcasecmp(name, "LEFTARROW"))   return HID_KEY_ARROW_LEFT;
  if (!strcasecmp(name, "RIGHT") || !strcasecmp(name, "RIGHTARROW")) return HID_KEY_ARROW_RIGHT;
  if (!strcasecmp(name, "HOME"))                                 return HID_KEY_HOME;
  if (!strcasecmp(name, "END"))                                  return HID_KEY_END;
  if (name[0] && !name[1]) {                                     // single printable char
    uint8_t m, kc;
    if (hid_usb_keycode_for(name[0], &m, &kc)) { *mod = m; return kc; }
  }
  return 0;
}
static uint8_t mod_for(const char* name) {
  if (!strcasecmp(name, "GUI") || !strcasecmp(name, "WINDOWS") || !strcasecmp(name, "WIN"))
    return KEYBOARD_MODIFIER_LEFTGUI;
  if (!strcasecmp(name, "CTRL") || !strcasecmp(name, "CONTROL")) return KEYBOARD_MODIFIER_LEFTCTRL;
  if (!strcasecmp(name, "ALT"))                                  return KEYBOARD_MODIFIER_LEFTALT;
  if (!strcasecmp(name, "SHIFT"))                                return KEYBOARD_MODIFIER_LEFTSHIFT;
  return 0;
}

static void hid_string(const char* s) {
  s_keys += strlen(s);
  if (hid_live()) {
    for (const char* p = s; *p && !s_abort; p++) { hid_usb_type_char(*p); delay(BADUSB_DEFAULT_GAP); }
    return;
  }
  ESP_LOGW(TAG, "[dry-run] STRING \"%s\"", s);
}

// Press a combo: a line of modifier words + an optional final key (e.g. "CTRL ALT DELETE",
// "GUI r"). tokens[0..n). Pure dry-run logging when HID isn't live.
static void hid_combo(char tokens[][16], int n) {
  s_keys++;
  if (hid_live()) {
    uint8_t mods = 0, final_key = 0;
    for (int i = 0; i < n; i++) {
      uint8_t m = mod_for(tokens[i]);
      if (m) mods |= m;
      else { uint8_t km; uint8_t kc = key_for(tokens[i], &km); if (kc) { final_key = kc; mods |= km; } }
    }
    hid_usb_press(mods, final_key);
    delay(BADUSB_DEFAULT_GAP * 2);
    hid_usb_release_all();
    return;
  }
  char joined[128] = {0};
  for (int i = 0; i < n; i++) { strncat(joined, tokens[i], sizeof(joined) - strlen(joined) - 2); strncat(joined, " ", 2); }
  ESP_LOGW(TAG, "[dry-run] KEY %s", joined);
}

// ---- DuckyScript parser (verbatim from mod/badusb) --------------------------
static void run_script(const char* script) {
  s_running = true; s_abort = false; s_runs++; s_lines_run = 0;
  uint32_t default_delay = BADUSB_DEFAULT_GAP;

  const char* p = script;
  int lines = 0;
  while (*p && !s_abort && lines < BADUSB_MAX_LINES) {
    char line[256]; int li = 0;
    while (*p && *p != '\n' && li < (int)sizeof(line) - 1) line[li++] = *p++;
    line[li] = 0;
    if (*p == '\n') p++;
    lines++;

    char* t = line; while (*t == ' ' || *t == '\t' || *t == '\r') t++;
    if (!*t) continue;

    char cmd[16]; int ci = 0;
    while (t[ci] && t[ci] != ' ' && ci < (int)sizeof(cmd) - 1) { cmd[ci] = t[ci]; ci++; }
    cmd[ci] = 0;
    const char* rest = t[ci] ? t + ci + 1 : t + ci;

    if (!strcasecmp(cmd, "REM")) {
      continue;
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
  if (hid_live()) hid_usb_release_all();   // never leave a modifier latched on the host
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
  ESP_LOGW(TAG, "RUN payload='%s' mode=%s armed=1", s_payload_name,
           hid_live() ? "HID(live)" : "dry-run");
  run_script(s_script);
  ESP_LOGW(TAG, "RUN done: %u line(s), %u keystroke(s)", s_lines_run, s_keys);
}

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
  // PER-SESSION arm gate: a weapon must NEVER survive a power-cycle.
  if (config_get_bool(CFG_BADUSB_ARMED, false)) config_set_bool(CFG_BADUSB_ARMED, false);
  strncpy(s_script, DEFAULT_PAYLOAD, sizeof(s_script) - 1);
  s_script[sizeof(s_script) - 1] = 0;
  return true;
}

static void badusb_start(void) {
  // USB is modal: only claim the port for HID when the operator locally selected usb.mode==hid.
  // A normal boot leaves the USB-Serial-JTAG console alone and badusb stays a dry-run engine.
  if (config_get_u32(CFG_USB_MODE, 0) == 1) hid_usb_init();
  xTaskCreatePinnedToCore(badusb_task, "badusb", 4096, NULL, 4, &s_task, 1);
  ESP_LOGI(TAG, "ready (disabled; gate=badusb_arm, backend=%s)",
           hid_live() ? "HID" : "dry-run");
}

static void badusb_stop(void) {
  s_abort = true;
  for (int i = 0; i < 50 && s_running; i++) vTaskDelay(pdMS_TO_TICKS(10));
  if (s_worker) { vTaskDelete(s_worker); s_worker = nullptr; }
  if (s_task)   { vTaskDelete(s_task);   s_task = nullptr; }
}

static cJSON* badusb_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j,   "armed", armed());
  cJSON_AddBoolToObject(j,   "hid",   hid_live());
  cJSON_AddBoolToObject(j,   "run",   s_running);
  cJSON_AddNumberToObject(j, "runs",  s_runs);
  cJSON_AddNumberToObject(j, "refus", s_refused);
  cJSON_AddNumberToObject(j, "keys",  s_keys);
  return j;
}

extern const bee_module_t mod_badusb;
const bee_module_t mod_badusb = {
  "badusb",
  CAP_USES_USB,
  badusb_init, badusb_start, badusb_stop, nullptr, badusb_status,
};
