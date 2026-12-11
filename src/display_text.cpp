#include "display_text.h"

#include <string.h>

void toAscii(char* dest, const char* src, int max_len) {
  int n = 0;
  for (const uint8_t* p = (const uint8_t*)src; *p && n < max_len; p++) {
    if (*p < 0x80) dest[n++] = (*p < ' ') ? ' ' : *p;
    else if ((*p & 0xC0) == 0xC0) dest[n++] = '?';   // lead byte; continuation bytes are skipped
  }
  dest[n] = 0;
}

int wrapText(const char* src, Line out[], int max, uint16_t color) {
  char s[WRAP_SRC_MAX + 1];
  toAscii(s, src, WRAP_SRC_MAX);
  int n = 0, len = strlen(s), pos = 0;
  while (pos < len && n < max) {
    int take = len - pos;
    if (take > COLS) {
      take = COLS;
      for (int i = COLS; i > COLS / 2; i--) if (s[pos + i] == ' ') { take = i; break; }
    }
    memcpy(out[n].text, &s[pos], take);
    out[n].text[take] = 0;
    out[n++].color = color;
    pos += take;
    while (s[pos] == ' ') pos++;
  }
  return n;
}
