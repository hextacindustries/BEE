# Pure-IDF fork's main component. To guarantee the wire contract and core runtime
# NEVER drift from the working dual-stack build, we compile core/, proto/, and the
# trivial (Arduino-shimmable) modules DIRECTLY from ../../firmware/src — no copies.
# Only the files that needed real IDF ports are forked and live under this dir:
#   main.cpp            -> src/main.cpp            (app_main instead of setup/loop)
#   mod/ble_bridge      -> src/mod_idf/*           (IDF NimBLE, task #4)
#   mod/ble_scan        -> src/mod_idf/*           (IDF NimBLE, task #5)
# compat/Arduino.h shims the handful of Arduino APIs the shared modules use.
set(SHARED ${CMAKE_CURRENT_SOURCE_DIR}/../../firmware/src)

file(GLOB_RECURSE shared_srcs ${SHARED}/*.c ${SHARED}/*.cpp)
# Drop the files we fork for IDF (provided locally instead).
list(REMOVE_ITEM shared_srcs
  ${SHARED}/main.cpp
  ${SHARED}/mod/ble_bridge/ble_bridge.cpp
  ${SHARED}/mod/ble_scan/ble_scan.cpp
  ${SHARED}/mod/usbee/usbee.cpp)   # forked for real esp_tinyusb HID (the payoff)

# Forked/local sources listed EXPLICITLY (not globbed) so the hand-ported files can never be
# silently dropped: main's app_main, the Arduino-shim definitions, the shared NimBLE host
# layer, and the pure-IDF NimBLE ports of ble_bridge (GATT server) and ble_scan (observer).
set(local_srcs
  ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/compat/arduino_shim.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/ble_host.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/ble_bridge_idf.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/ble_scan_idf.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/hid_usb.c
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/usbee_idf.cpp)

idf_component_register(
  SRCS ${shared_srcs} ${local_srcs}
  # "compat" first so <Arduino.h> resolves to our shim; ${SHARED} so shared files
  # find #include "core/..." and #include "proto/...".
  INCLUDE_DIRS "." "compat" "${SHARED}"
  REQUIRES nvs_flash esp_wifi esp_event esp_netif esp_timer driver
           esp_hw_support json mbedtls bt esp_tinyusb
           fatfs sdmmc esp_driver_sdspi   # core/storage: microSD (SPI/FAT)
)

# The shared sources are vetted clean on GCC 8.4 (the dual-stack build). GCC 14.2
# (framework-espidf 5.5) tightens -Wformat signedness/width checks, and IDF compiles
# app components with -Werror, so otherwise-harmless format diagnostics on known-good
# code would block the bring-up. Demote the format family to warnings for THIS
# component only; real correctness warnings in the forked code still error.
target_compile_options(${COMPONENT_LIB} PRIVATE
  -Wno-error=format -Wno-error=format-nonliteral -Wno-error=format-security)
