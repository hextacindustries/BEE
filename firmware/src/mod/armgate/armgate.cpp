// mod/armgate — the PHYSICAL arm vector for the weapon-shaped modules (deauth + badusb).
//
// The ethics model (CLAUDE.md, ARCHITECTURE §2.4/§2.13) is: the weapon gates
// (CFG_DEAUTH_TEST_MODE, CFG_BADUSB_ARMED) are NEVER settable over BLE — arming requires a
// physically-present operator; only the FIRE/RUN *order* rides the phone link. This module is
// that physical operator: it owns the Xiao's onboard BOOT button (GPIO0, already on the board —
// no added hardware) and toggles both gates together on a deliberate long-press.
//
//   * PHYSICAL ONLY: reads GPIO0. There is no bus/BLE path into set_armed() — the phone cannot
//     reach it. The gate stays exactly as hard as before; this just gives the operator a way to
//     open it with their thumb instead of a bench build.
//   * DELIBERATE: a full ARM_HOLD_MS hold (not a tap) toggles, one toggle per press, so a
//     pocket bump or a reset-button fat-finger can't arm a weapon.
//   * PER-SESSION: the gates already boot closed (deauth/badusb clear them in their own init);
//     this module starts SAFE and never persists an armed state across a power-cycle — a reboot
//     is always a disarm.
//   * VISIBLE: the onboard user LED mirrors the state (solid = armed), and every toggle self-logs
//     a WARN line. The phone learns the state from ble_bridge's Status characteristic (byte 2).
//
// Delete this file + its registry line and the ONLY way to arm reverts to a bench build.
#include <Arduino.h>
#include "esp_log.h"
#include "core/module.h"
#include "core/config.h"

static const char* TAG = "armgate";

// The BOOT button on the Xiao ESP32-S3 is GPIO0 (a strapping pin at reset, a free input after
// boot). Pressed = LOW. External pull-up present; INPUT_PULLUP is belt-and-suspenders.
#define ARM_BTN_PIN   0
#define ARM_HOLD_MS   1500     // deliberate hold to toggle (a tap does nothing)

static bool     s_prev_down;
static uint32_t s_down_since;
static bool     s_fired_this_press;    // one toggle per hold, even if held longer
static bool     s_armed;               // session mirror of the two gates (they move together)
static uint32_t s_toggles;             // arm/safe transitions this session (status)

#ifdef LED_BUILTIN
// The Xiao's user LED is active-LOW (LOW = lit). Guard the whole thing so a board without a
// defined built-in LED still builds.
static inline void led_show(bool armed) { digitalWrite(LED_BUILTIN, armed ? LOW : HIGH); }
#else
static inline void led_show(bool) {}
#endif

// Flip BOTH weapon gates to `on`. config_set_bool is a core service (allowed); it is NOT the
// BLE CfgCb path, so this bypasses nothing — it IS the physically-present operator the gate
// requires. Both weapons arm/safe as one "STINGER hot" state.
static void set_armed(bool on) {
  s_armed = on;
  config_set_bool(CFG_DEAUTH_TEST_MODE, on);
  config_set_bool(CFG_BADUSB_ARMED, on);
  led_show(on);
  ESP_LOGW(TAG, "STINGER %s via BOOT button — deauth+badusb gates %s",
           on ? "ARMED" : "SAFED", on ? "OPEN" : "closed");
}

static bool armgate_init(void) {
  pinMode(ARM_BTN_PIN, INPUT_PULLUP);
#ifdef LED_BUILTIN
  pinMode(LED_BUILTIN, OUTPUT);
#endif
  // Boot SAFE. The gates are already closed at this point (deauth/badusb cleared them in their
  // own init, and this module never persists armed state), so reflect that on the LED.
  s_armed = false;
  led_show(false);
  return true;
}

static void armgate_start(void) {
  ESP_LOGI(TAG, "ready (SAFE; hold BOOT %ums to arm deauth+badusb)", ARM_HOLD_MS);
}

// Long-press edge detector, polled from the Core-1 loop (~50 ms cadence). Toggles once when a
// continuous hold first crosses ARM_HOLD_MS; re-arms on release.
static void armgate_tick(uint32_t now) {
  bool down = digitalRead(ARM_BTN_PIN) == LOW;      // pressed = LOW
  if (down && !s_prev_down) {                        // press began
    s_down_since = now;
    s_fired_this_press = false;
  }
  if (down && !s_fired_this_press && (now - s_down_since) >= ARM_HOLD_MS) {
    set_armed(!s_armed);
    s_toggles++;
    s_fired_this_press = true;                       // don't retrigger while still held
  }
  s_prev_down = down;
}

static cJSON* armgate_status(void) {
  cJSON* j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j,   "armed",   s_armed);    // both weapon gates open
  cJSON_AddNumberToObject(j, "toggles", s_toggles);  // BOOT-button transitions this session
  return j;
}

extern const bee_module_t mod_armgate;
const bee_module_t mod_armgate = {
  "armgate",
  0,                                                 // no radio/USB/PSRAM — just a GPIO
  armgate_init, armgate_start, nullptr, armgate_tick, armgate_status,
};
