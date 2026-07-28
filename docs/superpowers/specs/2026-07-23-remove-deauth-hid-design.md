# PROJECT BEE — Remove Offensive Capabilities (Deauth TX + HID Injection)

*Design spec · 2026-07-23 · scope: firmware, firmware-idf, mobile-app, docs*

## Goal

Pivot the product to **strictly recon / situational awareness** by physically removing
the two weapon-shaped capabilities:

1. **Deauthentication transmit** — the raw 802.11 deauth burst (`mod/deauth`).
2. **HID keystroke injection** — the USBEE DuckyScript-over-USB-HID engine (`mod_idf/usbee`).

The device keeps every *sensing* capability, including the ability to **detect** other
people's deauth/disassoc floods (that is situational awareness, not an attack).

## Explicit non-goals (kept intact)

- **Deauth/disassoc flood DETECTION** — `ANOM_DEAUTH` / `ANOM_DISASSOC`, the Alerts
  dashboard, "DEAUTH FLOOD" headlines. Passive recon; untouched.
- **netscan** (STA-connect + port scan), **pcap**, **CSI motion**, **wifi_enum**,
  **ble_scan**, **gossip**, **vpet**, **encrypted messaging** — untouched.

## Key decisions (confirmed with the user)

- **Wire/NVS numbering: preserve.** `command_op_t` already uses explicit hex values —
  removed ops just leave gaps. `config_key_t` uses implicit sequential numbering, so its
  remaining members get **pinned to explicit values** and removed slots (4, 5, 13) are left
  as reserved-do-not-reuse gaps. The Dart mirrors already hard-code values, so they stay
  aligned with zero renumber risk.
- **Scope: recon + netscan stay**; only offensive deauth TX and HID injection are removed.

## Removal map

### firmware/ (shared core, compiled by the IDF build)
- **Delete** `src/mod/deauth/deauth.cpp` (raw TX burst + the `ieee80211_raw_frame_sanity_check`
  override that makes spoofed deauth possible).
- `core/registry.cpp` — drop `mod_deauth` + `mod_usbee` externs and table entries.
- `core/evt.h` — remove `deauth_cmd_t`, its `evt_t` union arm, and `CMD_DEAUTH_FIRE`,
  `CMD_USBEE_RUN`, `CMD_USBEE_STOP`. **Keep** `ANOM_DEAUTH`/`ANOM_DISASSOC`.
- `core/config.h` — remove `CFG_DEAUTH_TEST_MODE` (4), `CFG_USB_MODE` (5), `CFG_USBEE_ARMED`
  (13); pin explicit values on the survivors; leave reserved gaps.
- `core/config.cpp` — drop the three `nvs_key()` cases.
- `core/radio.h` / `core/radio.cpp` — remove the `RADIO_WIFI_RAWTX` mode (deauth-only).
- `core/storage.{h,cpp}` — remove `STORAGE_SCRIPT_DIR` and the `/scripts` dir creation
  (DuckyScript payload store; nothing else uses it).

### firmware-idf/
- **Delete** `src/mod_idf/usbee_idf.cpp`, `usbee_idf.h`, `hid_usb.c`, `hid_usb.h`.
- `src/CMakeLists.txt` — drop the two local srcs and the `esp_tinyusb` requirement; update
  the fork-rationale comment.
- `platformio.ini` — remove `-Wl,--allow-multiple-definition` (paired with deauth) + comments.
- `sdkconfig.defaults` — remove `CONFIG_TINYUSB_HID_COUNT`; reword the USB-console / NVS-bond /
  FATFS-LFN comments that reference Ducky/HID. Keep console-on-USB-Serial-JTAG, NVS bonds, LFN.
- `src/idf_component.yml` — remove the `esp_tinyusb` dependency.
- `src/mod_idf/ble_bridge_idf.cpp` — drop the usbee/hid includes; the `A_SCRIPTLIST`/
  `A_SCRIPTSELECT` chars, UUIDs, and cases; the `CMD_DEAUTH_FIRE` special-case in `A_COMMAND`
  (falls through to the generic op path); the deauth/hid **caps byte** in the Status notify
  (emit `{mode, channel}` only); and gut `cfg_key_is_gated` to `return false` (no gated keys
  remain).

### mobile-app/
- `lib/protocol/wire.dart` — remove `deauthFire`/`usbeeRun`/`usbeeStop` from `BeeCommand`;
  `deauthTestMode`/`usbMode`/`usbeeArmed` from `BeeConfigKey` (explicit values already);
  `isGatedOverBle` → `false`; delete `buildDeauthFire`, `parseScriptList`, `buildScriptSelect`.
- `lib/protocol/gatt.dart` — remove `chrScriptList` / `chrScriptSelect`.
- `lib/services/ble_service.dart` — remove `caps`/`deauthAvail`/`duckyLive`/`reportsCaps` and
  their `_onStatus` parsing; `sendDeauthFire`; the whole script-picker surface; the
  skip-fire-confirm mechanism (only STINGER used it).
- `lib/main.dart` — remove the **STINGER** tab (nav item, route case, `_StingerScreen`,
  `_broadcastMac`), the DEAUTH/DUCKY cap chips, the caps-derived firmware string, and the
  skip-fire-confirm settings card. Keep the Alerts/threats dashboard.
- `test/protocol_test.dart` — drop the deauth-fire, gated-key, and script-list tests; keep the
  anomaly deauth-detection test. Ensure `widget_test.dart` still boots.

### docs / README
- Root `README.md` — remove the "Deauthentication PoC" feature bullet.
- `firmware/README.md` — remove the deauth/usbee command-table + config-key rows.

## Verification
- `flutter test` (mobile-app) must stay green.
- Firmware: full ESP-IDF compile likely can't run in this environment; verify by exhaustive
  grep that no reference to a removed symbol/file survives in compiled sources.
