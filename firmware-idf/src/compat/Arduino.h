// compat/Arduino.h — MINIMAL Arduino shim for PROJECT BEE's pure-IDF fork.
//
// The shared modules (../../firmware/src/mod/*) were written against the dual-stack
// Arduino build and #include <Arduino.h>. This shim provides ONLY the handful of
// Arduino APIs they actually use (verified by grep): millis/micros, delay(Microseconds),
// map, the digital GPIO trio + pin-mode constants, LED_BUILTIN, a console `Serial`, and
// an `ESP.getFreeHeap()`. It is deliberately NOT a general Arduino compatibility layer.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>   // C abs(int) — csi.cpp uses bare abs()
#include <string.h>   // strlen — SerialShim::write(const char*)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"

// ---- Timing -----------------------------------------------------------------
static inline uint32_t millis(void) { return (uint32_t)(esp_timer_get_time() / 1000ULL); }
static inline uint32_t micros(void) { return (uint32_t)esp_timer_get_time(); }
static inline void delay(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
static inline void delayMicroseconds(uint32_t us) { esp_rom_delay_us(us); }

// ---- Math -------------------------------------------------------------------
// A plain function (Arduino's real signature), NOT a macro, so it can't collide with
// std::map or other identifiers in shared TUs that pull in the STL.
static inline long map(long x, long in_min, long in_max, long out_min, long out_max) {
  return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

// ---- Digital GPIO -----------------------------------------------------------
#define LOW  0
#define HIGH 1
#define INPUT         0x01
#define OUTPUT        0x03
#define INPUT_PULLUP  0x05
// Xiao ESP32-S3 onboard user LED is GPIO21 (active-LOW). Define it so armgate's
// LED_BUILTIN-guarded arm indicator keeps working under pure-IDF.
#define LED_BUILTIN 21

static inline void pinMode(int pin, int mode) {
  gpio_config_t c = {};
  c.pin_bit_mask = 1ULL << pin;
  c.intr_type = GPIO_INTR_DISABLE;
  if (mode == OUTPUT) {
    c.mode = GPIO_MODE_OUTPUT;
  } else {
    c.mode = GPIO_MODE_INPUT;
    if (mode == INPUT_PULLUP) c.pull_up_en = GPIO_PULLUP_ENABLE;
  }
  gpio_config(&c);
}
static inline int  digitalRead(int pin) { return gpio_get_level((gpio_num_t)pin); }
static inline void digitalWrite(int pin, int v) { gpio_set_level((gpio_num_t)pin, v ? 1 : 0); }

// ---- Console Serial (→ stdout, i.e. USB-Serial-JTAG console) -----------------
struct SerialShim {
  void   begin(unsigned long) {}
  void   flush(void) { fflush(stdout); }
  size_t write(uint8_t b) { return fwrite(&b, 1, 1, stdout); }
  size_t write(const uint8_t* buf, size_t n) { return fwrite(buf, 1, n, stdout); }
  // Arduino's Print exposes char* overloads too; pcap emits framing with Serial.write("PCAP:",5).
  size_t write(const char* buf, size_t n) { return fwrite(buf, 1, n, stdout); }
  size_t write(const char* s) { return fwrite(s, 1, strlen(s), stdout); }
  int    printf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
};
extern SerialShim Serial;

// ---- ESP.getFreeHeap() ------------------------------------------------------
struct EspClass {
  uint32_t getFreeHeap(void) { return (uint32_t)esp_get_free_heap_size(); }
};
extern EspClass ESP;
