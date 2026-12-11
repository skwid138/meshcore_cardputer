#pragma once
// Text for the ASCII-only 8x16 font. No Arduino here, so it is tested on the host (test/host).
//
// Messages, names and channel texts are UTF-8. The font has no glyphs past ASCII, so what is drawn is a printable
// ASCII form of the text: é shows as e, ß as ss, the curly apostrophe phones type as ', the ellipsis as ... Only the
// display changes: stored and sent text keeps its bytes.

#include <limits.h>
#include <stdint.h>

#define COLS 30   // chars per row: 240 px / 8 px

// toAscii() never makes more than this many chars from n bytes: no code point shows as more than 3 chars and every
// code point past ASCII takes at least 2 bytes, a flag (two 4-byte code points) shows as 4, and ASCII and each
// ill-formed byte give at most 1 char.
#define ASCII_MAX(n) ((n) * 3 / 2)

// Shows src (UTF-8) as printable ASCII in dest, which needs max_len + 1 bytes (at least 1, even when max_len <= 0):
// at most max_len chars, always NUL-terminated ("" when max_len <= 0). dest and src must not overlap. Reads src up
// to its NUL, and never more than src_max bytes of it.
//  - ASCII stays as it is, except control chars, which show as spaces.
//  - Other code points show as their ASCII form (see display_text.cpp), each one whole or not at all: the output
//    stops before the first one that doesn't fit, so "..." is never cut to "..".
//  - A code point with no ASCII form shows as one '?', and so does each ill-formed piece of UTF-8: a stray byte, a
//    cut-off sequence, and each byte of an overlong, surrogate or out-of-range one (U+FFFD substitution of maximal
//    subparts).
void toAscii(char* dest, const char* src, int max_len, int src_max = INT_MAX);

// Chat bubbles: the longest text wrapText() shows whole (MeshCore's MAX_TEXT_LEN), and the most lines that takes.
// Only text longer than COLS is broken, and each line but the last uses at least COLS / 2 + 2 chars of it (it ends
// at a space past COLS / 2, which goes too, or is COLS long). So N > COLS chars take at most
// (N - COLS - 1) / (COLS / 2 + 2) + 2 lines: 14 for 240. (With these mappings a 160-byte text takes at most 13: the
// test shows the worst case.)
#define WRAP_SRC_MAX   160
#define WRAP_LINES_MAX ((ASCII_MAX(WRAP_SRC_MAX) - COLS - 1) / (COLS / 2 + 2) + 2)

struct Line { char text[COLS + 1]; uint16_t color; };

// Word-wraps the ASCII form of src into at most max lines of at most COLS chars. Returns the number of lines. Reads
// at most WRAP_SRC_MAX bytes of src: a message's text field is that long, and one read back damaged may have no NUL.
int wrapText(const char* src, Line out[], int max, uint16_t color);

// A list row: the ASCII form of right (NULL = none), at most COLS chars, goes against the right edge; left gets what
// is left of the row, a space apart, so the two never touch. l and r need COLS + 1 bytes each.
void rowText(char* l, char* r, const char* left, const char* right);

// Exposed for the tests. Decodes one code point strictly (no overlong forms, surrogates or values past U+10FFFF)
// from at most avail >= 1 bytes: returns the bytes used (at least 1, never past a NUL or avail), and sets *cp to -1
// for an ill-formed piece.
int utf8Next(const uint8_t* p, int avail, int32_t* cp);

// Exposed for the tests. How one code point shows: NULL = it has no ASCII form ('?'), "" = nothing (a zero-width
// mark), else 1 to 3 printable chars. buf is used for some of them.
const char* translit(int32_t cp, char buf[4]);
