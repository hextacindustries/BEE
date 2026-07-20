#include "core/netscan_target.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// RAM-only: these buffers are deliberately NOT backed by NVS (see header). A WiFi
// passphrase must not persist to flash on a badge that gets handed around.
static char s_ssid[33];
static char s_pass[64];
static bool s_set;
static SemaphoreHandle_t s_mtx;

void netscan_target_init(void) {
  if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
}

void netscan_target_set(const char* ssid, const char* pass) {
  if (!s_mtx) return;
  xSemaphoreTake(s_mtx, portMAX_DELAY);
  strncpy(s_ssid, ssid ? ssid : "", sizeof s_ssid - 1); s_ssid[sizeof s_ssid - 1] = 0;
  strncpy(s_pass, pass ? pass : "", sizeof s_pass - 1); s_pass[sizeof s_pass - 1] = 0;
  s_set = s_ssid[0] != 0;
  xSemaphoreGive(s_mtx);
}

bool netscan_target_get(char* ssid, size_t ssid_cap, char* pass, size_t pass_cap) {
  if (!s_mtx) return false;
  xSemaphoreTake(s_mtx, portMAX_DELAY);
  bool ok = s_set;
  if (ok) {
    strncpy(ssid, s_ssid, ssid_cap - 1); ssid[ssid_cap - 1] = 0;
    strncpy(pass, s_pass, pass_cap - 1); pass[pass_cap - 1] = 0;
  }
  xSemaphoreGive(s_mtx);
  return ok;
}

void netscan_target_clear(void) {
  if (!s_mtx) return;
  xSemaphoreTake(s_mtx, portMAX_DELAY);
  memset(s_ssid, 0, sizeof s_ssid);
  memset(s_pass, 0, sizeof s_pass);
  s_set = false;
  xSemaphoreGive(s_mtx);
}
