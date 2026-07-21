// mod_idf/hid_usb — the pure-IDF fork's real USB HID keyboard backend (the fork's payoff).
//
// esp_tinyusb owns the USB-OTG PHY; we drive the raw tud_hid_* device API to enumerate as a
// boot-protocol keyboard and inject keystrokes. badusb_idf.cpp's DuckyScript engine calls into
// this instead of the dual-stack build's Arduino USBHIDKeyboard. Bringing this up claims the
// USB port (GPIO19/20) away from the USB-Serial-JTAG console — USB is modal (ARCHITECTURE
// §2.13), so we only init it when the operator has locally selected usb.mode=hid.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Install the TinyUSB driver as a single HID keyboard interface and start the USB task. Idempotent;
// returns true once the stack is installed. Call only when usb.mode==hid (it takes the USB PHY).
bool hid_usb_init(void);

// True once the host has mounted us and the HID endpoint can accept a report.
bool hid_usb_ready(void);

// Send one key chord (modifier bitmask = TinyUSB KEYBOARD_MODIFIER_*, keycode = HID_KEY_*),
// then release. Blocks briefly for the endpoint. keycode 0 with a non-zero modifier presses
// modifiers alone. Waits up to ~... for readiness; no-op if never mounted.
void hid_usb_tap(uint8_t modifier, uint8_t keycode);

// Press/hold a chord WITHOUT releasing (for building CTRL+ALT+DEL style combos), and the
// matching release-everything. Used by the DuckyScript combo path.
void hid_usb_press(uint8_t modifier, uint8_t keycode);
void hid_usb_release_all(void);

// Map one ASCII byte to (modifier, keycode) via TinyUSB's conversion table and tap it. Returns
// false for bytes with no keyboard mapping (caller counts/skips). This is the STRING path.
bool hid_usb_type_char(char c);

// Resolve one ASCII byte to its (modifier, keycode) WITHOUT sending — for building combos where
// a printable key is the final member (e.g. GUI+r). Returns false if the byte has no mapping.
bool hid_usb_keycode_for(char c, uint8_t* modifier, uint8_t* keycode);

#ifdef __cplusplus
}
#endif
