// mod_idf/hid_usb — real USB HID keyboard over esp_tinyusb (see hid_usb.h). Single boot-protocol
// keyboard interface; the raw tud_hid_* device API. esp_tinyusb runs its own USB task, so we only
// install the driver and push reports (gated on tud_hid_ready()).
#include "mod_idf/hid_usb.h"
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "class/hid/hid_device.h"

static const char* TAG = "hid_usb";

// ---- HID report descriptor: one boot keyboard, no report ID (report_id 0) ----
static const uint8_t s_hid_report_desc[] = {
  TUD_HID_REPORT_DESC_KEYBOARD()
};

// ---- USB device descriptor: an Espressif-VID HID keyboard ----
static const tusb_desc_device_t s_device_desc = {
  .bLength            = sizeof(tusb_desc_device_t),
  .bDescriptorType    = TUSB_DESC_DEVICE,
  .bcdUSB             = 0x0200,
  .bDeviceClass       = 0x00,          // class defined at interface level (HID)
  .bDeviceSubClass    = 0x00,
  .bDeviceProtocol    = 0x00,
  .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
  .idVendor           = 0x303A,        // Espressif
  .idProduct          = 0x4004,
  .bcdDevice          = 0x0100,
  .iManufacturer      = 0x01,
  .iProduct           = 0x02,
  .iSerialNumber      = 0x03,
  .bNumConfigurations = 0x01,
};

// ---- configuration descriptor: config header + one HID interface ----
enum { ITF_NUM_HID = 0, ITF_NUM_TOTAL };
#define EPNUM_HID  0x81   // IN endpoint 1
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN)

static const uint8_t s_config_desc[] = {
  // config number, interface count, string index, total length, attributes, power (mA)
  TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN,
                        TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
  // interface number, string index, boot protocol, report desc len, EP IN addr, size, poll ms
  TUD_HID_DESCRIPTOR(ITF_NUM_HID, 0, HID_ITF_PROTOCOL_KEYBOARD,
                     sizeof(s_hid_report_desc), EPNUM_HID, CFG_TUD_HID_EP_BUFSIZE, 5),
};

// ---- string descriptors (index 0 = language) ----
static const char* s_str_desc[] = {
  (const char[]){ 0x09, 0x04 },   // 0: English (0x0409)
  "PROJECT BEE",                  // 1: manufacturer
  "BEE HID",                      // 2: product
  "BEE-HID-01",                   // 3: serial
};

// ---- TinyUSB HID callbacks (required by the device stack) --------------------
const uint8_t* tud_hid_descriptor_report_cb(uint8_t instance) {
  (void)instance;
  return s_hid_report_desc;
}
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t* buffer, uint16_t reqlen) {
  (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
  return 0;   // no input reports served on GET_REPORT
}
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const* buffer, uint16_t bufsize) {
  (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)bufsize;
  // Host LED state (caps/num lock) arrives here; the injector ignores it.
}

// ---- ASCII → HID keycode table (TinyUSB-provided initializer) ----------------
static const uint8_t s_ascii2kc[128][2] = { HID_ASCII_TO_KEYCODE };

// ---- driver install ----------------------------------------------------------
static bool s_installed;

bool hid_usb_init(void) {
  if (s_installed) return true;
  tinyusb_config_t cfg = {
    .device_descriptor        = &s_device_desc,
    .string_descriptor        = s_str_desc,
    .string_descriptor_count  = sizeof(s_str_desc) / sizeof(s_str_desc[0]),
    .external_phy             = false,
    .configuration_descriptor = s_config_desc,
  };
  esp_err_t err = tinyusb_driver_install(&cfg);
  if (err != ESP_OK) { ESP_LOGE(TAG, "tinyusb_driver_install failed: %d", err); return false; }
  s_installed = true;
  ESP_LOGW(TAG, "USB HID keyboard installed (USB port is now HID, not console)");
  return true;
}

bool hid_usb_ready(void) { return s_installed && tud_hid_ready(); }

// Block until the endpoint can take a report, or give up (~500 ms) if never mounted.
static bool wait_ready(void) {
  for (int i = 0; i < 100; i++) {
    if (hid_usb_ready()) return true;
    vTaskDelay(pdMS_TO_TICKS(5));
  }
  return false;
}

void hid_usb_press(uint8_t modifier, uint8_t keycode) {
  if (!wait_ready()) return;
  uint8_t kc[6] = { keycode, 0, 0, 0, 0, 0 };
  tud_hid_keyboard_report(0, modifier, keycode ? kc : NULL);
}
void hid_usb_release_all(void) {
  if (!wait_ready()) return;
  tud_hid_keyboard_report(0, 0, NULL);
}
void hid_usb_tap(uint8_t modifier, uint8_t keycode) {
  hid_usb_press(modifier, keycode);
  hid_usb_release_all();     // wait_ready() inside each call paces press→release
}
bool hid_usb_keycode_for(char c, uint8_t* modifier, uint8_t* keycode) {
  if ((uint8_t)c >= 128) return false;
  uint8_t kc = s_ascii2kc[(uint8_t)c][1];
  if (!kc) return false;
  *keycode  = kc;
  *modifier = s_ascii2kc[(uint8_t)c][0] ? KEYBOARD_MODIFIER_LEFTSHIFT : 0;
  return true;
}
bool hid_usb_type_char(char c) {
  uint8_t mod, kc;
  if (!hid_usb_keycode_for(c, &mod, &kc)) return false;
  hid_usb_tap(mod, kc);
  return true;
}
