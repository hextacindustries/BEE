// PROJECT BEE — BLE threat-detection TEST BEACON
// ---------------------------------------------------------------------------
// Flash this to a spare ESP32. It cycles through the four BLE signatures that
// the BEE firmware's ble_scan classify_ble() flags (see
// firmware-idf/src/mod_idf/ble_scan_idf.cpp), ~6 s each, so you can watch the
// BEE app's RECON / threats dashboard light up each one in turn.
//
// It is BENIGN: it only sets a BLE advertised name / manufacturer-data bytes.
// It does not skim cards, track anyone, or attack anything — it just makes a
// harmless beacon that *looks like* those devices to a detector, so you can
// validate BEE's detection logic on the bench.
//
// Signatures — KEEP IN SYNC with ble_scan_idf.cpp (classify_ble) and
// evt.h (anom_subtype_t). App headline it should produce in parentheses:
//   SKIMMER : complete local name "JDY-08" (a BLE UART bridge; app: SKIMMER MODULE?)
//   FLIPPER : manufacturer company ID 0x0FBA            (app: FLIPPER ZERO)
//   AIRTAG  : Apple mfg 0x004C, payload byte[2] == 0x12 (app: FIND MY TRACKER)
//   FLOCK   : XUNTONG mfg 0x09C8, payload contains "TN" (app: FLOCK CAMERA)
//
// Board: any ESP32 with BLE (classic ESP32 / S3 / C3 / …).
// Lib:   NimBLE-Arduino ^1.4.2 (same major API the BEE firmware uses).

#include <Arduino.h>
#include <NimBLEDevice.h>

// Pin this board to ONE signature (0..3) to run several boards at once as four
// distinct "devices"; leave at -1 to cycle all four on a single board.
//   0 = SKIMMER   1 = FLIPPER   2 = AIRTAG   3 = FLOCK
#define FIXED_SIG (-1)

// Persistence-engine test mode. When 1, the board ignores the signature cycle and instead
// advertises a FIXED PUBLIC BLE address with a stable name ("BEE-PERSIST-01") that never
// rotates — so a BEE classifies it TIER_STABLE and can accrue time/location persistence.
// Use it to exercise mod/persist (carry it between two AP areas, or run two BEEs).
#define PERSIST_MODE 0
#define PERSIST_NAME "BEE-PERSIST-01"

#define DWELL_MS 6000  // how long each signature advertises before the next

enum Sig { SIG_SKIMMER, SIG_FLIPPER, SIG_AIRTAG, SIG_FLOCK, SIG_COUNT };

static NimBLEAdvertising* g_adv = nullptr;

static const char* sig_label(Sig s) {
  switch (s) {
    case SIG_SKIMMER: return "SKIMMER  -> name \"JDY-08\"         (app: SKIMMER MODULE?)";
    case SIG_FLIPPER: return "FLIPPER  -> mfg 0x0FBA             (app: FLIPPER ZERO)";
    case SIG_AIRTAG:  return "AIRTAG   -> Apple 0x004C type 0x12 (app: FIND MY TRACKER)";
    case SIG_FLOCK:   return "FLOCK    -> XUNTONG 0x09C8 'TN'    (app: FLOCK CAMERA)";
    default:          return "?";
  }
}

// Manufacturer-data payloads. First two bytes are the company ID, little-endian
// (so 0x0FBA rides the wire as BA 0F). The detector only needs the leading bytes
// shown above; the rest is short, plausible filler.
static void set_signature(Sig s) {
  g_adv->stop();
  NimBLEAdvertisementData d;
  d.setFlags(0x06);  // LE General Discoverable + BR/EDR not supported

  switch (s) {
    case SIG_SKIMMER:
      d.setName("JDY-08");  // stock name of a CC2541 BLE UART bridge — one of the widened
                            // skimmer-module signatures (HC-05/06/08, HMSoft, BT05, MLT-BT05,
                            // JDY-08). A real BLE skimmer would more likely be this than a
                            // classic "HC-05" (which a BLE scanner can't see anyway).
      break;
    case SIG_FLIPPER:
      d.setManufacturerData(std::vector<uint8_t>{0xBA, 0x0F, 0x20});  // cid 0x0FBA + 1 filler byte
      break;
    case SIG_AIRTAG:
      d.setManufacturerData(std::vector<uint8_t>{
          0x4C, 0x00,             // Apple company ID
          0x12, 0x19,             // 0x12 = offline-finding type (detector checks byte[2]==0x12), 0x19 = len
          0x10, 0x00, 0xAA, 0xBB, 0xCC, 0xDD});  // short fake status + key bytes
      break;
    case SIG_FLOCK:
      d.setManufacturerData(std::vector<uint8_t>{0xC8, 0x09, 'T', 'N', '0', '1'});  // cid 0x09C8 + "TN" serial
      break;
    default:
      break;
  }
  g_adv->setAdvertisementData(d);
  g_adv->start();
}

void setup() {
  Serial.begin(115200);
  delay(300);
  NimBLEDevice::init("");
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);  // loudest TX so a BEE hears it across the bench
  g_adv = NimBLEDevice::getAdvertising();
  Serial.println();
  Serial.println("PROJECT BEE test-beacon up.");
#if PERSIST_MODE
  NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_PUBLIC);   // fixed public address — never rotates
  {
    NimBLEAdvertisementData d;
    d.setFlags(0x06);
    d.setName(PERSIST_NAME);
    g_adv->setAdvertisementData(d);
    g_adv->start();
  }
  Serial.println("PERSIST MODE: fixed public address, stable name \"" PERSIST_NAME "\" (TIER_STABLE).");
  Serial.println("Carry between two AP areas, or run two BEEs, to accrue location-persistence.");
  return;
#endif
#if FIXED_SIG >= 0
  Serial.printf("Pinned to one signature: %s\n", sig_label((Sig)FIXED_SIG));
#else
  Serial.println("Cycling all four BLE threat signatures every 6 s.");
#endif
  Serial.println("Watch the BEE app RECON/threats dashboard, or the BEE serial log (registry: ble_scan sniffs++).");
}

void loop() {
#if PERSIST_MODE
  static uint32_t pn = 0;
  Serial.printf("[beacon] PERSIST advertising \"%s\" (%lus)\n", PERSIST_NAME,
                (unsigned long)(++pn * 5));
  delay(5000);
  return;
#endif
#if FIXED_SIG >= 0
  static bool started = false;
  if (!started) {
    set_signature((Sig)FIXED_SIG);
    Serial.printf("[beacon] pinned: %s\n", sig_label((Sig)FIXED_SIG));
    started = true;
  }
  delay(1000);
#else
  static int i = 0;
  set_signature((Sig)i);
  Serial.printf("[beacon] now advertising: %s\n", sig_label((Sig)i));
  delay(DWELL_MS);
  i = (i + 1) % SIG_COUNT;
#endif
}
