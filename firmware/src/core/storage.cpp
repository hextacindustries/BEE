// core/storage.cpp — microSD mount + auto-prep (see storage.h).
#include "core/storage.h"
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "sdmmc_cmd.h"

static const char* TAG = "storage";

// ---- WIRING (compile-time) --------------------------------------------------
// Set these to match how the SD reader is soldered to the Xiao. Default = the Xiao ESP32-S3
// labeled SPI bus + CS on D1. All four must be free GPIOs (not USB DP/DM 19/20, not a strapping
// pin held at boot). Move any of them freely; SPI does not care which pins as long as they're
// valid outputs/inputs.
#define SD_SPI_HOST   SPI2_HOST
#define SD_PIN_SCK    7    // D8
#define SD_PIN_MISO   8    // D9
#define SD_PIN_MOSI   9    // D10
#define SD_PIN_CS     44   // D7 — groups CS with SCK/MISO/MOSI (D7-D10) on the one board edge.
                           // GPIO44 is UART0 RX by default, but the console is on USB-Serial-JTAG,
                           // so it's a free GPIO here. (Was D2/GPIO3, the Expansion Board's CS.)

static bool s_ready;
static sdmmc_card_t* s_card;

// mkdir that treats "already exists" as success — the whole point of auto-prep.
static bool ensure_dir(const char* path) {
  if (mkdir(path, 0777) == 0) { ESP_LOGI(TAG, "created %s", path); return true; }
  if (errno == EEXIST) return true;
  ESP_LOGW(TAG, "mkdir %s failed (errno=%d)", path, errno);
  return false;
}

void storage_init(void) {
  if (s_ready) return;

  spi_bus_config_t bus = {};
  bus.mosi_io_num     = SD_PIN_MOSI;
  bus.miso_io_num     = SD_PIN_MISO;
  bus.sclk_io_num     = SD_PIN_SCK;
  bus.quadwp_io_num   = -1;
  bus.quadhd_io_num   = -1;
  bus.max_transfer_sz = 4000;
  esp_err_t err = spi_bus_initialize(SD_SPI_HOST, &bus, SDSPI_DEFAULT_DMA);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "SPI bus init failed (%s) — no SD storage", esp_err_to_name(err));
    return;
  }

  sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
  dev.gpio_cs = (gpio_num_t)SD_PIN_CS;
  dev.host_id = SD_SPI_HOST;

  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SD_SPI_HOST;

  // format_if_mount_failed = false ON PURPOSE: never silently erase a card that fails to mount
  // (it may hold data in a filesystem we don't recognize). A blank card ships FAT-formatted, so
  // auto-prep still works out of the box; a truly unformatted card gets a clear hint below.
  esp_vfs_fat_sdmmc_mount_config_t mcfg = {};
  mcfg.format_if_mount_failed = false;
  mcfg.max_files              = 5;
  mcfg.allocation_unit_size   = 16 * 1024;

  err = esp_vfs_fat_sdspi_mount(STORAGE_MOUNT_POINT, &host, &dev, &mcfg, &s_card);
  if (err != ESP_OK) {
    if (err == ESP_FAIL)
      ESP_LOGW(TAG, "mount failed — is the card FAT-formatted? Running without SD storage");
    else
      ESP_LOGW(TAG, "SD init failed (%s) — check wiring/card. Running without SD storage",
               esp_err_to_name(err));
    spi_bus_free(SD_SPI_HOST);
    return;
  }

  // Auto-prep the folder structure.
  bool ok = ensure_dir(STORAGE_PCAP_DIR);
  if (!ok) {
    ESP_LOGW(TAG, "card mounted but folder prep failed — running without SD storage");
    esp_vfs_fat_sdcard_unmount(STORAGE_MOUNT_POINT, s_card);
    s_card = nullptr;
    spi_bus_free(SD_SPI_HOST);
    return;
  }

  s_ready = true;
  ESP_LOGI(TAG, "SD ready: %s (%llu MB), %s prepped",
           s_card->cid.name, ((uint64_t)s_card->csd.capacity * s_card->csd.sector_size) >> 20,
           STORAGE_PCAP_DIR);
}

bool storage_ready(void) { return s_ready; }

uint32_t storage_free_kb(void) {
  if (!s_ready) return 0;
  uint64_t total = 0, freeb = 0;
  // VFS-level query keyed on the mount point (f_getfree wants a FATFS drive path, not /sdcard).
  if (esp_vfs_fat_info(STORAGE_MOUNT_POINT, &total, &freeb) != ESP_OK) return 0;
  return (uint32_t)(freeb >> 10);
}
