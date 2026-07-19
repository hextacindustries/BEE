# PlatformIO builds src/ as the project's main IDF component. Glob so new module
# files under src/ (e.g. src/mod/wifi_enum/*.cpp) compile with no edit here.
file(GLOB_RECURSE app_sources ${CMAKE_CURRENT_SOURCE_DIR}/*.c ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)

idf_component_register(
  SRCS ${app_sources}
  INCLUDE_DIRS "."          # so #include "core/bus.h" resolves from src root
  # NOTE: don't list `arduino` here — PlatformIO injects it as a global build
  # requirement, so its headers are visible without a REQUIRES entry (naming it
  # makes the component resolver fail).
  REQUIRES nvs_flash esp_wifi esp_event esp_netif json
)
