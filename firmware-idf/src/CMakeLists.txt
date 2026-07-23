# Pure-IDF firmware — the single build (the dual-stack arduino+espidf build was retired
# 2026-07-21). The shared wire contract and core runtime live in ../../firmware/src (core/,
# proto/, and the trivial Arduino-shimmable modules); we compile them DIRECTLY from there —
# no copies — so this component and that shared tree can never drift. The files that needed
# real IDF ports are forked and live under THIS dir (their Arduino originals were removed from
# the shared tree when the dual-stack build went away):
#   main.cpp        -> src/main.cpp                     (app_main instead of setup/loop)
#   mod/ble_bridge  -> src/mod_idf/ble_bridge_idf.cpp   (IDF NimBLE)   [keeps ble_uuids.h shared]
#   mod/ble_scan    -> src/mod_idf/ble_scan_idf.cpp     (IDF NimBLE)
# compat/Arduino.h shims the handful of Arduino APIs the shared modules use.
set(SHARED ${CMAKE_CURRENT_SOURCE_DIR}/../../firmware/src)

# core/, proto/, and the shared modules. main + the NimBLE/USB modules are provided locally
# (below), not in SHARED, so nothing needs excluding from this glob. NOTE: the glob is evaluated
# at CMake configure time; a newly-added shared file (e.g. a new mod/) needs a clean/reconfigure
# (`pio run -t fullclean` or delete .pio/build) to be picked up. CONFIGURE_DEPENDS is NOT usable
# here — IDF's component-requirements scan runs in script mode, which rejects it.
file(GLOB_RECURSE shared_srcs ${SHARED}/*.c ${SHARED}/*.cpp)

# Forked/local sources listed EXPLICITLY (not globbed) so the hand-ported files can never be
# silently dropped: main's app_main, the Arduino-shim definitions, the shared NimBLE host
# layer, and the pure-IDF NimBLE ports of ble_bridge (GATT server) and ble_scan (observer).
set(local_srcs
  ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/compat/arduino_shim.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/ble_host.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/ble_bridge_idf.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/mod_idf/ble_scan_idf.cpp)

idf_component_register(
  SRCS ${shared_srcs} ${local_srcs}
  # "compat" first so <Arduino.h> resolves to our shim; ${SHARED} so shared files
  # find #include "core/..." and #include "proto/...".
  INCLUDE_DIRS "." "compat" "${SHARED}"
  REQUIRES nvs_flash esp_wifi esp_event esp_netif esp_timer driver
           esp_hw_support json mbedtls bt
           fatfs sdmmc esp_driver_sdspi   # core/storage: microSD (SPI/FAT)
)

# The shared sources are vetted clean on GCC 8.4 (the dual-stack build). GCC 14.2
# (framework-espidf 5.5) tightens -Wformat signedness/width checks, and IDF compiles
# app components with -Werror, so otherwise-harmless format diagnostics on known-good
# code would block the bring-up. Demote the format family to warnings for THIS
# component only; real correctness warnings in the forked code still error.
target_compile_options(${COMPONENT_LIB} PRIVATE
  -Wno-error=format -Wno-error=format-nonliteral -Wno-error=format-security)
