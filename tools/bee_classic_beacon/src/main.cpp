// PROJECT BEE — Bluetooth CLASSIC skimmer test beacon (the NEGATIVE test)
// ---------------------------------------------------------------------------
// Flash this to an ORIGINAL ESP32 (the classic one with BR/EDR — NOT an S3/C3).
// It makes the board discoverable over Bluetooth Classic (BR/EDR inquiry) under
// the name "HC-05" — exactly how a real card-skimmer serial module presents
// itself. Then point a BEE at it.
//
// The expected result is that the BEE says NOTHING. The BEE is a Xiao ESP32-S3,
// which is BLE-only silicon: it has no Bluetooth Classic radio and cannot run a
// BR/EDR inquiry, so it cannot see a genuine classic HC-05 skimmer at all. This
// sketch exists to PROVE that gap on real hardware, not to make the BEE detect
// classic devices (no firmware change on an S3 can do that).
//
// Contrast with tools/bee_test_beacon (BLE): that one advertises the "HC-05"
// NAME over BLE, which the BEE's BLE-only scanner CAN match — proving the
// matcher logic while sidestepping this hardware wall. This beacon is the other
// half of the honest story: a real classic module is invisible to the BEE.
//
// It is BENIGN: it only makes a discoverable SPP device with a name. It does not
// skim cards, pair, capture, or attack anything.
//
// Board: original ESP32 only (esp32dev). Will NOT compile for S3/C3 — they have
// no Bluetooth Classic, which is the whole point.

#include <Arduino.h>

#if !defined(CONFIG_BT_ENABLED) || !defined(CONFIG_BLUEDROID_ENABLED)
#error "Bluetooth Classic is not available on this chip. Use an ORIGINAL ESP32 (esp32dev), not an S3/C3. That the S3 can't build this IS the finding."
#endif

#include "BluetoothSerial.h"

// The name a real HC-05 skimmer module ships with. Change to "HC-06"/"HC-03" to
// mimic those variants; all are classic BR/EDR serial bridges.
#define CLASSIC_NAME "HC-05"

BluetoothSerial SerialBT;

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("PROJECT BEE — Bluetooth CLASSIC skimmer test beacon");

  // begin(name) starts SPP and makes the device discoverable via BR/EDR inquiry
  // under CLASSIC_NAME — the same thing a genuine HC-05 module does on power-up.
  if (!SerialBT.begin(CLASSIC_NAME)) {
    Serial.println("[beacon] BluetoothSerial.begin FAILED — is this a classic ESP32?");
    return;
  }

  Serial.printf("[beacon] discoverable over Bluetooth CLASSIC (BR/EDR) as \"%s\"\n", CLASSIC_NAME);
  Serial.println("[beacon] EXPECTED on the BEE: nothing. A Xiao ESP32-S3 is BLE-only");
  Serial.println("[beacon] and cannot see a classic device. Silence here = the gap, proven.");
  Serial.println("[beacon] Sanity check: your PHONE's Bluetooth device list SHOULD show \"HC-05\".");
}

void loop() {
  // Nothing to do — the radio stays discoverable on its own. Heartbeat so you
  // can see the board is alive while you watch the BEE (correctly) ignore it.
  static uint32_t n = 0;
  Serial.printf("[beacon] still advertising \"%s\" over classic BR/EDR (%lus)\n",
                CLASSIC_NAME, (unsigned long)(++n * 5));
  delay(5000);
}
