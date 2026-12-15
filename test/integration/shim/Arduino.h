#pragma once
// Host stand-in for the few Arduino calls store.cpp makes (test/integration only).
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern uint32_t fake_millis;   // the test's clock
inline uint32_t millis() { return fake_millis; }

struct FakeSerial {
  int lines = 0;
  char last[256] = {};
  explicit operator bool() const { return true; }
  void println(const char* s) {
    lines++;
    snprintf(last, sizeof(last), "%s", s);
  }
  __attribute__((format(printf, 2, 3))) int printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(last, sizeof(last), fmt, ap);
    va_end(ap);
    lines++;
    return n;
  }
};
extern FakeSerial Serial;

struct FakeEsp {
  int restarts = 0;
  void restart() { restarts++; }
};
extern FakeEsp ESP;
