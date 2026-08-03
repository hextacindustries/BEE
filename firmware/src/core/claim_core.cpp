#include "core/claim_core.h"
#include <string.h>
#include <stdio.h>

void claim_core_init(claim_state_t* s, uint32_t seed) {
  if (s->code[0] == 0) {
    unsigned v = (unsigned)(seed % 1000000u);
    snprintf(s->code, sizeof(s->code), "%06u", v);
  }
}

bool claim_core_latch_owner(claim_state_t* s, const uint8_t owner[7]) {
  if (s->claimed) return false;
  memcpy(s->owner, owner, 7);
  s->claimed = true;
  return true;
}

bool claim_core_is_owner(const claim_state_t* s, const uint8_t addr[7]) {
  return s->claimed && memcmp(s->owner, addr, 7) == 0;
}

void claim_core_set_name(claim_state_t* s, const char* name) {
  size_t n = strnlen(name, 20);
  memcpy(s->name, name, n);
  s->name[n] = 0;
}

void claim_core_release(claim_state_t* s) {
  s->claimed = false;
  memset(s->owner, 0, 7);
  s->name[0] = 0;
}
