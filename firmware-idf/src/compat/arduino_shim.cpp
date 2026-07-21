// Definitions for the compat/Arduino.h shim globals (see that header).
#include "Arduino.h"
#include <cstdarg>

SerialShim Serial;
EspClass   ESP;

int SerialShim::printf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int n = vprintf(fmt, ap);
  va_end(ap);
  return n;
}
