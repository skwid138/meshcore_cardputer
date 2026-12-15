#pragma once
// Host stand-in for the few Arduino calls store.cpp makes (test/integration only).
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern uint32_t fake_millis;   // the test's clock
inline uint32_t millis() { return fake_millis; }

// Lines as the serial monitor shows them: #9 6755551's msgsSave() builds one line from two calls (printf, then
// println() or a printf ending in "\n"), so text is gathered in cur and a line ends at "\n" or println(); last is the
// last whole line, without its "\n".
struct FakeSerial {
  int lines = 0;
  char last[256] = {};
  char prev[256] = {};   // the line before last
  char cur[256] = {};
  explicit operator bool() const { return true; }
  void add(const char* s) {
    for (; *s; s++) {
      size_t n = strlen(cur);
      if (*s == '\n') {
        endLine();
      } else if (n + 1 < sizeof(cur)) {
        cur[n] = *s;
        cur[n + 1] = 0;
      }
    }
  }
  void endLine() {
    memcpy(prev, last, sizeof(prev));
    snprintf(last, sizeof(last), "%s", cur);
    cur[0] = 0;
    lines++;
  }
  void println() { endLine(); }
  void println(const char* s) {
    add(s);
    endLine();
  }
  __attribute__((format(printf, 2, 3))) int printf(const char* fmt, ...) {
    char text[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    add(text);
    return n;
  }
};
extern FakeSerial Serial;

struct FakeEsp {
  int restarts = 0;
  void restart() { restarts++; }
};
extern FakeEsp ESP;
