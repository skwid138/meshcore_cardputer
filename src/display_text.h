#pragma once
// Text for the ASCII-only 8x16 font. No Arduino here, so it can be tested on the host.

#include <stdint.h>

#define COLS 30   // chars per row: 240 px / 8 px

// The 8x16 font is ASCII only: shows each UTF-8 sequence (emoji etc.) as a single '?'. dest needs max_len + 1 bytes.
void toAscii(char* dest, const char* src, int max_len);

#define WRAP_SRC_MAX 160   // the longest text wrapText() shows whole: MeshCore's MAX_TEXT_LEN

struct Line { char text[COLS + 1]; uint16_t color; };

// Word-wraps src into at most max lines of at most COLS chars. Returns the number of lines.
int wrapText(const char* src, Line out[], int max, uint16_t color);
