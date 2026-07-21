// core/storage.h — microSD (SPI/FAT) storage as a shared core service.
//
// A blank, FAT-formatted card in, and the BEE self-preps it: on boot it mounts the card and
// ensures /pcaps (capture sink) and /scripts (DuckyScript payloads) exist, creating them if
// absent so the operator never has to hand-make folders on 50 cards. A shared core service —
// NOT a module — because both pcap (writer) and usbee (reader) depend on it, and modules must
// never call each other (they go through the bus or a core service like this / config / radio).
//
// Graceful degradation (LoRa-style): no card, bad wiring, or an unrecognized filesystem is NOT
// fatal — storage_init() logs, marks the card unavailable, and boot continues. Callers gate on
// storage_ready(). We deliberately do NOT auto-format on mount failure: silently erasing a card
// the operator may have populated is a data-loss footgun. An unformatted card logs a clear
// "FAT-format the card" hint instead.
//
// Wiring is compile-time (SD_PIN_* in storage.cpp) — set those to match how the reader is
// soldered. Default matches the Seeed XIAO Expansion Board Base's onboard microSD: the Xiao
// labeled SPI bus (SCK=D8/GPIO7, MISO=D9/GPIO8, MOSI=D10/GPIO9) with CS on D2/GPIO3.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define STORAGE_MOUNT_POINT "/sdcard"
#define STORAGE_PCAP_DIR    STORAGE_MOUNT_POINT "/pcaps"
#define STORAGE_SCRIPT_DIR  STORAGE_MOUNT_POINT "/scripts"

// Mount the card and ensure the standard folders exist. Call once in boot AFTER config_init()
// and BEFORE registry_init_all(), so modules can query storage_ready() during their init().
// Idempotent-safe to call once; re-mounting is not supported (card is fixed at boot).
void storage_init(void);

// True once a card is mounted and the folder structure is ready for file I/O.
bool storage_ready(void);

// Free space on the card in KiB (0 when not ready). Cheap-ish (FATFS f_getfree); callers that
// poll should cache — it is not meant to be called per-record.
uint32_t storage_free_kb(void);
