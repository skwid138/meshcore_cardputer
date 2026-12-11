// Host tests for src/display_text.cpp (no Arduino, no hardware): ./test/host/run.sh
// All text here is made up for the tests.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "../../src/display_text.h"

static_assert(sizeof("ß") == 3, "this file must be compiled as UTF-8");

static int failures = 0;
static long checks = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    checks++;                                                      \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// The toAscii() this replaces (v0.5.0 src/ui.cpp), kept as the reference for what must not change.
static void oldToAscii(char* dest, const char* src, int max_len) {
  int n = 0;
  for (const uint8_t* p = (const uint8_t*)src; *p && n < max_len; p++) {
    if (*p < 0x80) dest[n++] = (*p < ' ') ? ' ' : *p;
    else if ((*p & 0xC0) == 0xC0) dest[n++] = '?';
  }
  dest[n] = 0;
}

// The chat wrap this replaces (v0.5.0 src/ui_screens.cpp wrap()), kept as the reference for where lines break.
static int oldWrap(const char* src, Line out[], int max, uint16_t color) {
  char s[160 + 1];
  oldToAscii(s, src, 160);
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

// src in a heap block of exactly its size, so the sanitizer sees any read past the terminator.
static char* exactCopy(const std::string& s) {
  char* h = (char*)malloc(s.size() + 1);
  memcpy(h, s.c_str(), s.size() + 1);
  return h;
}

// toAscii() from an exact-size copy of src into a buffer of exactly max_len + 1 bytes followed by canaries; checks
// that nothing is written past the buffer and that src is left as it was.
static std::string conv(const std::string& src, int max_len) {
  const int cap = max_len > 0 ? max_len + 1 : 1;
  std::vector<char> d(cap + 8, '#');
  char* h = exactCopy(src);
  toAscii(d.data(), h, max_len);
  for (size_t i = cap; i < d.size(); i++) CHECK(d[i] == '#');
  CHECK(memcmp(h, src.c_str(), src.size() + 1) == 0);
  free(h);
  return std::string(d.data());
}
static std::string conv(const std::string& src) { return conv(src, 1000); }

static std::string enc(uint32_t cp) {
  std::string s;
  if (cp < 0x80) {
    s += (char)cp;
  } else if (cp < 0x800) {
    s += (char)(0xC0 | cp >> 6);
    s += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    s += (char)(0xE0 | cp >> 12);
    s += (char)(0x80 | (cp >> 6 & 0x3F));
    s += (char)(0x80 | (cp & 0x3F));
  } else {
    s += (char)(0xF0 | cp >> 18);
    s += (char)(0x80 | (cp >> 12 & 0x3F));
    s += (char)(0x80 | (cp >> 6 & 0x3F));
    s += (char)(0x80 | (cp & 0x3F));
  }
  return s;
}

static bool printable(const std::string& s) {   // what reaches drawString: 0x20..0x7E (0x7F only from a 0x7F)
  for (unsigned char c : s)
    if (c < 0x20 || c > 0x7E) return false;
  return true;
}

static uint32_t rng = 0x79790001u;   // fixed seed: the same cases every run
static uint32_t rnd() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}

struct Case { const char* in; const char* out; };

static void expectAll(const Case* cases, int n) {
  for (int i = 0; i < n; i++) {
    std::string got = conv(cases[i].in);
    if (got != cases[i].out) {
      printf("  FAIL \"%s\" -> \"%s\", want \"%s\"\n", cases[i].in, got.c_str(), cases[i].out);
      failures++;
    }
    checks++;
  }
}
#define EXPECT_ALL(...)                                     \
  do {                                                      \
    static const Case c[] = { __VA_ARGS__ };                \
    expectAll(c, sizeof(c) / sizeof(c[0]));                 \
  } while (0)

// ---------------------------------------------------------------- every code point

static void testEveryScalar() {
  int mapped = 0, dropped = 0, unmapped = 0, bad = 0;
  for (uint32_t cp = 1; cp <= 0x10FFFF; cp++) {
    if (cp >= 0xD800 && cp <= 0xDFFF) continue;
    std::string in = enc(cp);
    std::string out = conv(in);
    // decoding: every scalar value comes back whole
    int32_t got = -2;
    int used = utf8Next((const uint8_t*)in.c_str(), 4, &got);
    bool ok = used == (int)in.size() && got == (int32_t)cp;
    // output: printable, at most 3 chars, within the ASCII_MAX bound, and what translit() says
    ok = ok && (printable(out) || (cp == 0x7F && out == "\x7F"));
    if (cp < 0x80) ok = ok && out == std::string(1, cp < 0x20 ? ' ' : (char)cp);   // ASCII as before
    ok = ok && out.size() <= 3 && (int)out.size() <= ASCII_MAX((int)in.size());
    char buf[4];
    const char* t = translit((int32_t)cp, buf);
    ok = ok && (t ? out == t : out == "?");
    // whole or nothing: one char less room shows nothing
    if (!out.empty()) ok = ok && conv(in, (int)out.size() - 1).empty();
    if (!ok && bad++ < 10) printf("  FAIL U+%04X -> \"%s\"\n", cp, out.c_str());
    if (cp >= 0x80) {
      if (!t) unmapped++;
      else if (!*t) dropped++;
      else mapped++;
    }
  }
  CHECK(bad == 0);
  char buf[4];
  CHECK(translit(-1, buf) == NULL);
  printf("  code points >= U+0080: %d mapped, %d shown as nothing, %d shown as '?'\n", mapped, dropped, unmapped);
}

// ---------------------------------------------------------------- decoding

// Reference for one step of decoding, built from the encoder rather than from byte ranges: the longest prefix of p
// that starts some well-formed sequence is one "maximal subpart" (Unicode 3.9, U+FFFD substitution of maximal
// subparts, as CPython's errors="replace" does). It is a code point if complete, else one ill-formed piece.
static std::vector<uint64_t> prefixes;   // sorted keys (length << 32 | bytes) of every prefix of every scalar's encoding
static uint64_t key(const std::string& s) {
  uint64_t k = 0;
  for (unsigned char c : s) k = k << 8 | c;
  return (uint64_t)s.size() << 32 | k;
}
static void buildPrefixes() {
  for (uint32_t cp = 1; cp <= 0x10FFFF; cp++) {
    if (cp >= 0xD800 && cp <= 0xDFFF) continue;
    std::string e = enc(cp);
    for (size_t k = 1; k <= e.size(); k++) prefixes.push_back(key(e.substr(0, k)));
  }
  std::sort(prefixes.begin(), prefixes.end());
  prefixes.erase(std::unique(prefixes.begin(), prefixes.end()), prefixes.end());
}
static bool isPrefix(const std::string& s) { return std::binary_search(prefixes.begin(), prefixes.end(), key(s)); }

static void refNext(const std::string& s, size_t i, int* used, int32_t* cp) {
  size_t k = 0;
  while (i + k < s.size() && k < 4 && isPrefix(s.substr(i, k + 1))) k++;
  if (k == 0) {
    *used = 1;
    *cp = -1;
    return;
  }
  std::string piece = s.substr(i, k);
  // complete iff it is a scalar's whole encoding (the set holds only prefixes of valid ones)
  const uint8_t* b = (const uint8_t*)piece.c_str();
  uint32_t v = k == 1 ? b[0] : k == 2 ? (b[0] & 0x1F) << 6 | (b[1] & 0x3F)
             : k == 3 ? (b[0] & 0x0F) << 12 | (b[1] & 0x3F) << 6 | (b[2] & 0x3F)
                      : (b[0] & 0x07) << 18 | (b[1] & 0x3F) << 12 | (b[2] & 0x3F) << 6 | (b[3] & 0x3F);
  *used = (int)k;
  *cp = enc(v) == piece ? (int32_t)v : -1;
}

static bool sameDecoding(const std::string& s) {
  size_t i = 0;
  const uint8_t* p = (const uint8_t*)s.c_str();
  while (i < s.size()) {
    int ru, du;
    int32_t rc, dc;
    refNext(s, i, &ru, &rc);
    du = utf8Next(p + i, 4, &dc);
    if (ru != du || rc != dc) return false;
    i += du;
  }
  return true;
}

static void testDecoderAgainstReference() {
  buildPrefixes();
  int bad = 0;
  // every 1- and 2-byte string
  for (int a = 1; a < 256; a++) {
    for (int b = 0; b < 256; b++) {
      std::string s(1, (char)a);
      if (b) s += (char)b;
      if (!sameDecoding(s) && bad++ < 10) printf("  FAIL decoding %02X %02X\n", a, b);
    }
  }
  // every 3- and 4-byte string over the bytes where the rules change
  static const uint8_t EDGES[] = { 0x01, 0x41, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xBF, 0xC0, 0xC1, 0xC2, 0xDF,
                                   0xE0, 0xE1, 0xEC, 0xED, 0xEE, 0xEF, 0xF0, 0xF1, 0xF3, 0xF4, 0xF5, 0xFF };
  const int n = sizeof(EDGES);
  for (int a = 0; a < n; a++)
    for (int b = 0; b < n; b++)
      for (int c = 0; c < n; c++)
        for (int d = 0; d <= n; d++) {
          std::string s;
          s += (char)EDGES[a];
          s += (char)EDGES[b];
          s += (char)EDGES[c];
          if (d < n) s += (char)EDGES[d];
          if (!sameDecoding(s) && bad++ < 10) printf("  FAIL decoding %s\n", s.c_str());
        }
  CHECK(bad == 0);
}

static void testMalformed() {
  EXPECT_ALL(
    { "\x80", "?" },                              // stray continuation byte
    { "a\x80\x80" "b", "a??b" },                  // two of them
    { "\xC0\x80", "??" },                         // overlong NUL (C0 and C1 never start anything)
    { "\xC1\xBF", "??" },
    { "\xE0\x80\x80", "???" },                    // overlong 3-byte: E0 needs A0..BF next
    { "\xE0\x9F\xBF", "???" },
    { "\xF0\x80\x80\x80", "????" },               // overlong 4-byte: F0 needs 90..BF next
    { "\xF0\x8F\xBF\xBF", "????" },
    { "\xED\xA0\x80", "???" },                    // UTF-16 surrogates
    { "\xED\xBF\xBF", "???" },
    { "\xF4\x90\x80\x80", "????" },               // past U+10FFFF
    { "\xF5\x80\x80\x80", "????" },               // F5..FF never valid
    { "\xFE", "?" }, { "\xFF", "?" },
    { "\xE2\x80", "?" },                          // cut off at the end: one piece
    { "\xE2\x80" "A", "?A" },                     // cut off before ASCII: the ASCII stays
    { "\xF0\x9F\x91", "?" },                      // a cut-off emoji
    { "\xF0\x9F\x91" "\xF0\x9F\x91\x8D", "??" },  // a cut-off emoji, then a whole one
    { "Zo\xC3", "Zo?" },                          // a name cut by snprintf after a lead byte
    { "\xE2\x80\x99", "'" },                      // and the whole sequence: U+2019
  );
  // nothing past the terminator is read: text ending in every cut-off start of a sequence, straight from heap
  // blocks of exactly its size (the sanitizer sees an over-read)
  static const char* CUT[] = { "\xC3", "\xE2", "\xE2\x80", "\xF0", "\xF0\x9F", "\xF0\x9F\x91", "\xF4\x8F\xBF",
                               "\xF0\xF0\xF0\xF0" };
  for (const char* cut : CUT) {
    for (int ascii = 0; ascii <= 2; ascii++) {
      std::string in = std::string(ascii, 'a') + cut;
      char* h = exactCopy(in);
      char d[16];
      toAscii(d, h, 15);
      CHECK(strspn(d, "a") == (size_t)ascii && strlen(d) > (size_t)ascii);
      Line l[2];
      CHECK(wrapText(h, l, 1, 0) == 1);
      free(h);
    }
  }
}

// ---------------------------------------------------------------- what text shows as

static void testAsciiUnchanged() {
  for (int c = 1; c < 0x80; c++) {
    char in[2] = { (char)c, 0 }, a[4], b[4];
    oldToAscii(a, in, 3);
    toAscii(b, in, 3);
    CHECK(strcmp(a, b) == 0);
  }
  for (int t = 0; t < 20000; t++) {
    char in[64];
    int len = rnd() % 63;
    for (int i = 0; i < len; i++) in[i] = (char)(1 + rnd() % 0x7F);
    in[len] = 0;
    int max = (int)(rnd() % 70) - 3;
    char a[80], b[80];
    oldToAscii(a, in, max);
    toAscii(b, in, max);
    CHECK(strcmp(a, b) == 0);
  }
}

static void testLanguages() {
  EXPECT_ALL(
    // phone "smart punctuation": what was typed as ' " -- ...
    { "It’s", "It's" },
    { "“Hi” ‘ok’", "\"Hi\" 'ok'" },
    { "Wait…", "Wait..." },
    { "a—b", "a--b" },
    { "1–2", "1-2" },
    { "−5", "-5" },
    { "It´s", "It's" },   // an acute accent typed as an apostrophe
    // German
    { "„Grüße aus Köln“", "\"Grusse aus Koln\"" },
    { "Mädchen, Öl, Übel", "Madchen, Ol, Ubel" },
    { "GROẞE STRAẞE", "GROSSE STRASSE" },
    { "‚ja‘", "'ja'" },
    // French, Spanish, Portuguese
    { "Crème brûlée à l’œuvre", "Creme brulee a l'oeuvre" },
    { "« Ça va ? »", "<< Ca va ? >>" },
    { "¿Qué tal? ¡Hola, señor!", "?Que tal? !Hola, senor!" },
    { "Ação, São Paulo", "Acao, Sao Paulo" },
    // Central European
    { "Łódź, Gdańsk, żółć", "Lodz, Gdansk, zolc" },
    { "Příliš žluťoučký kůň", "Prilis zlutoucky kun" },
    { "Ľubovňa, Dĺžka", "Lubovna, Dlzka" },
    { "Győr, Szőlő, űr", "Gyor, Szolo, ur" },
    { "Știință și țară", "Stiinta si tara" },   // Romanian, comma below
    { "Şi ţară", "Si tara" },                   // and the older cedilla forms
    { "İstanbul, ılık, ğ, ş", "Istanbul, ilik, g, s" },
    // Nordic, Icelandic, Dutch, Maltese, Esperanto, Sami, Greenlandic, Welsh
    { "Ærøskøbing, Åland", "AEroskobing, Aland" },
    { "Þórður, Eðvarð", "THordur, Edvard" },
    { "ĳs", "ijs" },
    { "Ħamrun", "Hamrun" },
    { "ĉu ĝi ŝanĝiĝis", "cu gi sangigis" },
    { "Ŋ ŋ ĸ", "N n q" },
    { "Ŵ ŷ ẁ ẃ ẅ", "W y w w w" },
    // Croatian digraph letters, Vietnamese, Pinyin
    { "ǅep, ǈubav, ǋiva", "Dzep, Ljubav, Njiva" },
    { "Tiếng Việt: Đường phố", "Tieng Viet: Duong pho" },
    { "Hà Nội, Huế, Cần Thơ", "Ha Noi, Hue, Can Tho" },
    { "Nǐ hǎo, lǜ", "Ni hao, lu" },
    // decomposed text (a letter, then its marks) shows as the composed letter does
    { "Café", "Cafe" },
    { "Việt", "Viet" },
    // ligatures from copied PDF text, fullwidth forms
    { "ﬁnd the ﬂow", "find the flow" },
    { "Ｈｅｌｌｏ＿ｗｏｒｌｄ！ ～１２３", "Hello_world! ~123" },
    // no ASCII form: other scripts stay one '?' per letter
    { "Привет", "??????" },
    { "Ωμέγα", "?????" },
    { "日本語", "???" },
    { "שלום", "????" },
    { "Ə ə", "? ?" },
  );
}

static void testSymbols() {
  EXPECT_ALL(
    { "25°C", "25degC" },
    { "£5, €5, ¥500, 5¢", "GBP5, EUR5, Y500, 5c" },
    { "© 2026 Acme™, Brand®", "(C) 2026 AcmeTM, Brand(R)" },
    { "1½ km, ¼ and ¾", "1.5 km, .25 and .75" },   // not "11/2": a fraction after a digit would misread
    { "±3", "+/-3" },
    { "10³ m², x¹", "10^3 m^2, x^1" },             // not "103": superscripts are exponents
    { "10⁶, 2⁰", "10^6, 2^0" },
    { "CO₂, H₂O", "CO2, H2O" },
    { "x ≤ y ≠ z ≥ w ≈ v", "x <= y != z >= w ~ v" },
    { "1920×1080, 6÷2", "1920x1080, 6/2" },
    { "5µs", "5us" },
    { "№ 5", "No 5" },
    { "Wow‼ What⁉", "Wow!! What!?" },
    { "A→B ← ↔ ⇒ ⇐ ⇔ ↑ ↓", "A->B <- <-> => <= <=> ^ v" },
    { "• item", "* item" },
    { "5′ 11″", "5' 11\"" },
    { "ª º ·", "a o ." },
    // every other mapped symbol, one group each
    { "‐‑‒–—―", "--------" },
    { "‘’‚‛“”„‟", "''''\"\"\"\"" },
    { "․‥…", "......" },
    { "‼‽⁇⁈⁉", "!!?!?" "?" "?!!?" },   // split: "??!" would be a trigraph
    { "«‹›»‖", "<<<>>>||" },
    { "⁄ ⁎ ∕ ∗ −", "/ * / * -" },
    { "℠ ™ № ℹ", "SM TM No i" },
    { "∼≈ ≪≫ ≠≤≥", "~~ <<>> !=<=>=" },
    { "←↑→↓↔⇐⇒⇔", "<-^->v<-><==><=>" },
    { "©®°±² ³ ¹«»¼½¾£€", "(C)(R)deg+/-^2 ^3 ^1<<>>.25.5.75GBPEUR" },
    { "⁰ ⁴ ⁵ ⁶ ⁷ ⁸ ⁹ ⁺ ⁻ ₀₁₂₃₄₅₆₇₈₉", "^0 ^4 ^5 ^6 ^7 ^8 ^9 ^+ ^- 0123456789" },
    // a run of superscripts is one exponent: one '^'
    { "10¹², 10⁻³, Ca²⁺, x²³, 2⁶⁴", "10^12, 10^-3, Ca^2+, x^23, 2^64" },
    { "m² m³", "m^2 m^3" },
    { "ʹʺʻʼʽ ˆˈˋː˜", "'\"''' ^'`:~" },
    { "ÆæÞþßẞ", "AEaeTHthssSS" },
    { "ĲĳŉŒœ", "IJij'nOEoe" },
    { "ǄǅǆǇǈǉǊǋǌ", "DZDzdzLJLjljNJNjnj" },
    { "ǱǲǳǢǣǼǽ", "DZDzdzAEaeAEae" },
    { "ƕƢƣȸȹỺỻ", "hvOIoidbqpLLll" },
    { "ﬀﬁﬂﬃﬄﬅﬆ", "fffiflffifflstst" },
    // fullwidth signs as their usual forms; one-to-one canonical equivalents as what they decompose to
    { "\uFFE0\uFFE1\uFFE4\uFFE5 \uFFE2\uFFE3\uFFE6", "cGBP|Y ???" },
    { "300 \u212A, 1 \u212B, \u0374\u037E\u0387\u1FEF\u1FFD", "300 K, 1 A, ';.`'" },
    // left as '?': no short ASCII form that can't misread
    { "¤ § ¶ ¬ ¨ ¯ ¸", "? ? ? ? ? ? ?" },
    { "⅓ ∞", "? ?" },
  );
}

// Every row of the letter tables. The two symbol rows are this file's own choices; the letter rows are what CLDR's
// Latin-ASCII transform (release-47) gives, with x for the multiplication sign ('?' = no ASCII form).
static void testTableRows() {
  EXPECT_ALL(
    { "\u00A0¡¢£¤¥¦§¨©ª«¬\u00AD®¯", " !cGBP?Y|??" "(C)a<<?(R)?" },   // split: "??(" would be a trigraph
    { "°±²³´µ¶·¸¹º»¼½¾¿", "deg+/-^23'u?.?^1o>>.25.5.75?" },
    { "ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏ", "AAAAAAAECEEEEIIII" },
    { "ÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞß", "DNOOOOOxOUUUUYTHss" },
    { "àáâãäåæçèéêëìíîï", "aaaaaaaeceeeeiiii" },
    { "ðñòóôõö÷øùúûüýþÿ", "dnooooo/ouuuuythy" },
    { "ĀāĂăĄąĆćĈĉĊċČčĎď", "AaAaAaCcCcCcCcDd" },
    { "ĐđĒēĔĕĖėĘęĚěĜĝĞğ", "DdEeEeEeEeEeGgGg" },
    { "ĠġĢģĤĥĦħĨĩĪīĬĭĮį", "GgGgHhHhIiIiIiIi" },
    { "İıĲĳĴĵĶķĸĹĺĻļĽľĿ", "IiIJijJjKkqLlLlLlL" },
    { "ŀŁłŃńŅņŇňŉŊŋŌōŎŏ", "lLlNnNnNn'nNnOoOo" },
    { "ŐőŒœŔŕŖŗŘřŚśŜŝŞş", "OoOEoeRrRrRrSsSsSs" },
    { "ŠšŢţŤťŦŧŨũŪūŬŭŮů", "SsTtTtTtUuUuUuUu" },
    { "ŰűŲųŴŵŶŷŸŹźŻżŽžſ", "UuUuWwYyYZzZzZzs" },
    { "ƀƁƂƃƄƅƆƇƈƉƊƋƌƍƎƏ", "bBBb???CcDDDd???" },
    { "ƐƑƒƓƔƕƖƗƘƙƚƛƜƝƞƟ", "EFfG?hvIIKkl??Nn?" },
    { "ƠơƢƣƤƥƦƧƨƩƪƫƬƭƮƯ", "OoOIoiPp?????tTtTU" },
    { "ưƱƲƳƴƵƶƷƸƹƺƻƼƽƾƿ", "u?VYyZz?????????" },
    { "ǀǁǂǃǄǅǆǇǈǉǊǋǌǍǎǏ", "????DZDzdzLJLjljNJNjnjAaI" },
    { "ǐǑǒǓǔǕǖǗǘǙǚǛǜǝǞǟ", "iOoUuUuUuUuUu?Aa" },
    { "ǠǡǢǣǤǥǦǧǨǩǪǫǬǭǮǯ", "AaAEaeGgGgKkOoOo??" },
    { "ǰǱǲǳǴǵǶǷǸǹǺǻǼǽǾǿ", "jDZDzdzGg??NnAaAEaeOo" },
    { "ȀȁȂȃȄȅȆȇȈȉȊȋȌȍȎȏ", "AaAaEeEeIiIiOoOo" },
    { "ȐȑȒȓȔȕȖȗȘșȚțȜȝȞȟ", "RrRrUuUuSsTt??Hh" },
    { "ȠȡȢȣȤȥȦȧȨȩȪȫȬȭȮȯ", "?d??ZzAaEeOoOoOo" },
    { "ȰȱȲȳȴȵȶȷȸȹȺȻȼȽȾȿ", "OoYylntjdbqpACcLTs" },
    { "ɀɁɂɃɄɅɆɇɈɉɊɋɌɍɎɏ", "z??BU?EeJj??RrYy" },
    { "ḀḁḂḃḄḅḆḇḈḉḊḋḌḍḎḏ", "AaBbBbBbCcDdDdDd" },
    { "ḐḑḒḓḔḕḖḗḘḙḚḛḜḝḞḟ", "DdDdEeEeEeEeEeFf" },
    { "ḠḡḢḣḤḥḦḧḨḩḪḫḬḭḮḯ", "GgHhHhHhHhHhIiIi" },
    { "ḰḱḲḳḴḵḶḷḸḹḺḻḼḽḾḿ", "KkKkKkLlLlLlLlMm" },
    { "ṀṁṂṃṄṅṆṇṈṉṊṋṌṍṎṏ", "MmMmNnNnNnNnOoOo" },
    { "ṐṑṒṓṔṕṖṗṘṙṚṛṜṝṞṟ", "OoOoPpPpRrRrRrRr" },
    { "ṠṡṢṣṤṥṦṧṨṩṪṫṬṭṮṯ", "SsSsSsSsSsTtTtTt" },
    { "ṰṱṲṳṴṵṶṷṸṹṺṻṼṽṾṿ", "TtUuUuUuUuUuVvVv" },
    { "ẀẁẂẃẄẅẆẇẈẉẊẋẌẍẎẏ", "WwWwWwWwWwXxXxYy" },
    { "ẐẑẒẓẔẕẖẗẘẙẚẛẜẝẞẟ", "ZzZzZzhtwyasssSS?" },
    { "ẠạẢảẤấẦầẨẩẪẫẬậẮắ", "AaAaAaAaAaAaAaAa" },
    { "ẰằẲẳẴẵẶặẸẹẺẻẼẽẾế", "AaAaAaAaEeEeEeEe" },
    { "ỀềỂểỄễỆệỈỉỊịỌọỎỏ", "EeEeEeEeIiIiOoOo" },
    { "ỐốỒồỔổỖỗỘộỚớỜờỞở", "OoOoOoOoOoOoOoOo" },
    { "ỠỡỢợỤụỦủỨứỪừỬửỮữ", "OoOoUuUuUuUuUuUu" },
    { "ỰựỲỳỴỵỶỷỸỹỺỻỼỽỾỿ", "UuYyYyYyYyLLllVvYy" },
  );
}

// The ends of every range: each code point just inside, and the one just outside.
static void testRangeEdges() {
  struct Edge { uint32_t cp; const char* out; };
  static const Edge EDGES[] = {
    { 0x007F, "\x7F" }, { 0x0080, " " }, { 0x009F, " " }, { 0x00A0, " " }, { 0x024F, "y" }, { 0x0250, "?" },
    { 0x1DFF, "" }, { 0x1E00, "A" }, { 0x1EFF, "y" }, { 0x1F00, "?" },
    { 0x206F, "" }, { 0x2070, "^0" }, { 0x2071, "?" }, { 0x2073, "?" }, { 0x2074, "^4" }, { 0x2079, "^9" },
    { 0x207A, "^+" }, { 0x207B, "^-" }, { 0x207C, "?" }, { 0x207F, "?" }, { 0x2080, "0" }, { 0x2089, "9" }, { 0x208A, "?" },
    { 0xFF00, "?" }, { 0xFF01, "!" }, { 0xFF5E, "~" }, { 0xFF5F, "?" }, { 0xFFDF, "?" }, { 0xFFE0, "c" },
    { 0xFFE6, "?" },
    { 0x1F1E5, "?" }, { 0x1F1E6, "?" }, { 0x1F1FF, "?" }, { 0x1F200, "?" },   // a regional indicator alone
    // shown as nothing
    { 0x00AC, "?" }, { 0x00AD, "" }, { 0x00AE, "(R)" }, { 0x02FF, "?" }, { 0x0300, "" }, { 0x036F, "" },
    { 0x0333, "" }, { 0x0334, "?" }, { 0x0338, "?" }, { 0x0339, "" }, { 0x1ABD, "" }, { 0x1ABE, "?" },
    { 0x1ABF, "" }, { 0x20D1, "" }, { 0x20D2, "?" }, { 0x20D3, "?" }, { 0x20D4, "" }, { 0x20D7, "" }, { 0x20D8, "?" },
    { 0x20DA, "?" }, { 0x20DB, "" }, { 0x20DF, "" }, { 0x20E0, "?" }, { 0x20E1, "" }, { 0x20E4, "" }, { 0x20E5, "?" },
    { 0x20E6, "?" }, { 0x20E7, "" }, { 0x20E9, "" }, { 0x20EA, "?" }, { 0x20EB, "?" }, { 0x20EC, "" },
    { 0x0370, "?" }, { 0x061B, "?" }, { 0x061C, "" }, { 0x061D, "?" }, { 0x1AAF, "?" }, { 0x1AB0, "" },
    { 0x1AFF, "" }, { 0x1B00, "?" }, { 0x1DBF, "?" }, { 0x1DC0, "" }, { 0x200C, "" }, { 0x200F, "" },
    { 0x2010, "-" }, { 0x2060, "" }, { 0x2064, "" }, { 0x2065, "?" }, { 0x2069, "?" }, { 0x206A, "" },
    { 0x20CF, "?" }, { 0x20D0, "" }, { 0x20FF, "" }, { 0x2100, "?" }, { 0xFDFF, "?" }, { 0xFE00, "" },
    { 0xFE0F, "" }, { 0xFE10, "?" }, { 0xFE1F, "?" }, { 0xFE20, "" }, { 0xFE2F, "" }, { 0xFE30, "?" },
    { 0xFEFE, "?" }, { 0xFEFF, "" }, { 0x1F3FA, "?" }, { 0x1F3FB, "" }, { 0x1F3FF, "" }, { 0x1F400, "?" },
    { 0xDFFFF, "?" }, { 0xE0000, "" }, { 0xE007F, "" }, { 0xE0080, "?" }, { 0xE00FF, "?" }, { 0xE0100, "" },
    { 0xE01EF, "" }, { 0xE01F0, "?" },
    // shown as a space
    { 0x167F, "?" }, { 0x1680, " " }, { 0x1681, "?" }, { 0x1FFF, "?" }, { 0x2000, " " }, { 0x200B, " " },
    { 0x2027, "?" }, { 0x2028, " " }, { 0x2029, " " }, { 0x202A, "?" }, { 0x202E, "?" }, { 0x202F, " " },
    { 0x2030, "?" }, { 0x205E, "?" }, { 0x205F, " " }, { 0x2FFF, "?" }, { 0x3000, " " }, { 0x3001, "?" },
  };
  for (const Edge& e : EDGES) {
    std::string got = conv(enc(e.cp));
    if (got != e.out) {
      printf("  FAIL U+%04X -> \"%s\", want \"%s\"\n", e.cp, got.c_str(), e.out);
      failures++;
    }
    checks++;
  }
}

static void testInvisibleAndControls() {
  EXPECT_ALL(
    { "Silben­trennung", "Silbentrennung" },   // soft hyphen: only ever shown at a line break
    { "a​b", "a b" },                          // zero-width space: a word break, shown as one
    { "10:30 PM", "10:30 PM" },                // narrow no-break space in phone time formats
    { "a b c　d", "a b c d" },
    { "a b", "a b" },
    { "é̂", "e" },                       // marks on a letter
    // overlays change what a char means, so they stay visible ('?'): decomposed ≠ ≰ ↛, struck-through text, a
    // prohibition sign; decorative frames don't (a circle, a keycap)
    { "a ≠ b, x ≰ y", "a =? b, x <=? y" },
    { "A ↛ B, C ⇏ D", "A ->? B, C =>? D" },
    { "$̶1̶0̶", "$?1?0?" },
    { "P⃠ a⃒ b⃥ c⃫ d̴ e᪾ f⃘", "P? a? b? c? d? e? f?" },
    { "a⃝ 1⃣", "a 1" },
    { "\U0001F44D\U0001F3FD", "?" },                // emoji + skin tone: one '?'
    { "❤️", "?" },                        // emoji + variation selector
    { "1️⃣", "1" },                       // keycap 1
    { "\U0001F468‍\U0001F469‍\U0001F467", "???" },   // a ZWJ sequence: one '?' per emoji
    // a flag (a pair of regional indicators): its two letters in brackets, so it doesn't run into the text; an
    // indicator without a partner is '?'
    { "\U0001F1E9\U0001F1EA \U0001F1FA\U0001F1F8", "[DE] [US]" },
    { "I love \U0001F1FA\U0001F1F8, Hi\U0001F1FA\U0001F1F8!", "I love [US], Hi[US]!" },
    { "\U0001F1EC\U0001F1E7\U0001F1EB\U0001F1F7\U0001F1E9\U0001F1EA", "[GB][FR][DE]" },
    { "\U0001F1FA\U0001F1F8\U0001F1E9", "[US]?" },
    { "\U0001F1FA x \U0001F1FA\uFE0F\U0001F1F8", "? x ??" },
    { "\U0001F1E6\U0001F1FF \U0001F1E5\U0001F1E6 \U0001F1FF\U0001F200", "[AZ] ?? ??" },   // the range's ends
    { "\U0001F3F4\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F", "?" },   // a tag-sequence flag
    { "﻿hi", "hi" },                           // byte order mark
    { "‎abc‏؜", "abc" },             // direction marks: they reorder nothing on this display
    { "a⁠b⁢c", "abc" },                   // word joiner, invisible times
    // embeddings, overrides and isolates stay visible: other screens show the text reordered
    { "abc‮def", "abc?def" },
    { "‪a‬", "?a?" },
    { "⁧abc⁩", "?abc?" },
    // controls show as spaces as before, and C1 controls now like C0 ones (v0.5.0 showed '?' for those)
    { "\xC2\x85" "a\tb\nc", " a b c" },
  );
}

// ---------------------------------------------------------------- bounds

// What toAscii(src, max_len) must give: the whole mappings, in order, up to the first that doesn't fit.
// A superscript continuing a run of them loses its '^'.
static bool isRegional(int32_t cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }
static bool isSuperscript(int32_t cp) {
  return cp == 0xB2 || cp == 0xB3 || cp == 0xB9 || cp == 0x2070 || (cp >= 0x2074 && cp <= 0x207B);
}
static std::string model(const std::string& src, int max_len) {
  std::string out;
  const uint8_t* p = (const uint8_t*)src.c_str();
  bool run = false;
  while (*p) {
    int32_t cp;
    p += utf8Next(p, 4, &cp);
    char buf[4];
    const char* t = translit(cp, buf);
    std::string s = t ? t : "?";
    if (isRegional(cp)) {   // a pair is a flag
      int32_t next = -1;
      int used = *p ? utf8Next(p, 4, &next) : 0;
      if (isRegional(next)) {
        s = std::string("[") + (char)('A' + cp - 0x1F1E6) + (char)('A' + next - 0x1F1E6) + "]";
        p += used;
      }
    }
    if (isSuperscript(cp) && run) s = s.substr(1);
    if ((int)(out.size() + s.size()) > max_len) break;
    out += s;
    run = isSuperscript(cp);
  }
  return out;
}

static std::string randomText(int bytes) {   // ASCII, spaces, expanding and shrinking code points, broken pieces
  static const char* PIECES[] = { "a", "Z", " ", "²", "⁻", "°", "£", "©", "½", "ß", "…", "’", "—", "€", "‼", "ﬃ", "é", "é",
                                  "​", "­", "\U0001F600", "\U0001F1E9", "Ж", "\xE2\x80", "\x80", "\xC3" };
  std::string s;
  while (true) {
    const char* p = PIECES[rnd() % (sizeof(PIECES) / sizeof(PIECES[0]))];
    if ((int)(s.size() + strlen(p)) > bytes) break;
    s += p;
  }
  return s;
}

static void testBounds() {
  CHECK(conv("abc", 0) == "");
  CHECK(conv("abc", -5) == "");
  CHECK(conv("", 5) == "");
  CHECK(conv("abc", 2) == "ab");
  CHECK(conv("ab…", 4) == "ab");   // "..." doesn't fit after "ab": stop, never ".."
  CHECK(conv("ab…", 5) == "ab...");
  CHECK(conv("ab…c", 5) == "ab...");
  CHECK(conv("°", 2) == "");
  CHECK(conv("°", 3) == "deg");
  CHECK(conv("x²", 2) == "x");
  CHECK(conv("x²", 3) == "x^2");
  CHECK(conv("x¹²", 3) == "x^1");   // a run's next digit is one more char
  CHECK(conv("x¹²", 4) == "x^12");
  CHECK(conv("\U0001F1FA\U0001F1F8", 3) == "");   // a flag whole or not at all
  CHECK(conv("\U0001F1FA\U0001F1F8", 4) == "[US]");
  CHECK(conv("ß", 1) == "");
  CHECK(conv("°a", 1) == "");      // stops at the first that doesn't fit, even if a later one would
  CHECK(conv("a​", 1) == "a");
  CHECK(conv("­" "a", 1) == "a");   // something shown as nothing costs nothing
  CHECK(conv("\U0001F600" "x", 1) == "?");
  // the most a text can grow: every byte pair a 3-char mapping
  std::string worst;
  for (int i = 0; i < 80; i++) worst += "£";
  CHECK(conv(worst).size() == (size_t)ASCII_MAX(worst.size()));
  // the capacities the screens use: status title 11, rows 0..COLS (left of a right part), toast COLS
  for (int t = 0; t < 20000; t++) {
    std::string in = randomText(rnd() % 60);
    int cap = t % (COLS + 2) - 1;   // -1 .. COLS
    std::string got = conv(in, cap);
    CHECK(got == model(in, cap));
  }
  // random bytes biased to UTF-8 lead and continuation bytes, every max_len: the bound, and printable output
  for (int t = 0; t < 200000; t++) {
    char in[48];
    int len = rnd() % 47;
    for (int i = 0; i < len; i++) {
      uint32_t r = rnd() % 10;
      in[i] = (char)(r < 3 ? 0x20 + rnd() % 0x5F : r < 6 ? 0x80 + rnd() % 0x40 : 0xC0 + rnd() % 0x40);
    }
    in[len] = 0;
    int max = (int)(rnd() % 80) - 2;
    std::string out = conv(in, max);
    CHECK((int)out.size() <= ASCII_MAX((int)strlen(in)));
    CHECK((int)out.size() <= (max > 0 ? max : 0));
    CHECK(printable(out));
    CHECK(out == model(in, max));
  }
}

// Text of code points without an ASCII form shows exactly as before: one '?' each.
static void testUnmappedAsBefore() {
  static const uint32_t NO_FORM[] = { 0x0416, 0x05D0, 0x0E01, 0x4E2D, 0x1F600, 0x1F44D, 0x10348, 0x221E };
  for (int t = 0; t < 5000; t++) {
    std::string in;
    int k = rnd() % 20;
    for (int i = 0; i < k; i++)
      in += (rnd() & 1) ? enc(NO_FORM[rnd() % 8]) : std::string(1, (char)('a' + rnd() % 26));
    char a[64], b[64];
    oldToAscii(a, in.c_str(), 40);
    toAscii(b, in.c_str(), 40);
    CHECK(strcmp(a, b) == 0);
  }
}

// ---------------------------------------------------------------- chat wrapping (the real wrapText)

// wrapText() from an exact-size copy of src: a canary line after max, src unchanged.
static int wrapChecked(const std::string& src, Line out[], int max) {
  char* h = exactCopy(src);
  memset(&out[max], '#', sizeof(Line));
  int n = wrapText(h, out, max, 7);
  for (size_t i = 0; i < sizeof(Line); i++) CHECK(((char*)&out[max])[i] == '#');
  CHECK(memcmp(h, src.c_str(), src.size() + 1) == 0);
  free(h);
  CHECK(n >= 0 && n <= max);
  for (int i = 0; i < n; i++) CHECK(strlen(out[i].text) <= COLS && out[i].color == 7);
  return n;
}

static std::string joined(const Line* l, int n) {
  std::string s;
  for (int i = 0; i < n; i++) s += l[i].text;
  return s;
}
static std::string noSpaces(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
  return s;
}

// Text that isn't terminated where it should be (a damaged message record): only src_max bytes are read.
static void testSourceLimit() {
  // toAscii() with a byte limit reads src as if it ended there: blocks of exactly the limit, no terminator
  static const char* TEXT[] = { "abcdefgh", "é…😀x", "\xF0\x9F\x98\x80\xF0\x9F", "\xE2\x80\xA6\xE2\x80\xA6\xE2",
                                "£°½\xC3", "\x80\xC0\xE0\xA0\x80",
                                "\U0001F1E9\U0001F1EA\U0001F1FA\U0001F1F8x",   // flags: a pair is read under the limit too
                                "\U0001F1E9\U0001F1EA\U0001F1FA" };
  for (const char* t : TEXT) {
    for (int lim = 1; lim <= (int)strlen(t); lim++) {
      char* h = (char*)malloc(lim);
      memcpy(h, t, lim);
      char d[32];
      toAscii(d, h, 31, lim);
      CHECK(d == conv(std::string(t, lim), 31));
      free(h);
    }
  }
  char* one = (char*)malloc(1);
  one[0] = 'x';
  char d[4];
  toAscii(d, one, 3, 0);   // nothing to read
  CHECK(d[0] == 0);
  free(one);
  // a full message field with no terminator: wrapText() reads WRAP_SRC_MAX bytes and stops
  char* h = (char*)malloc(WRAP_SRC_MAX);
  memset(h, 'x', WRAP_SRC_MAX);
  Line l[WRAP_LINES_MAX + 1];
  int n = wrapText(h, l, WRAP_LINES_MAX, 0);
  CHECK(joined(l, n) == std::string(WRAP_SRC_MAX, 'x'));
  memcpy(h + WRAP_SRC_MAX - 3, "\xF0\x9F\x98", 3);   // ending in a cut-off emoji: one '?', nothing past it read
  n = wrapText(h, l, WRAP_LINES_MAX, 0);
  CHECK(joined(l, n) == std::string(WRAP_SRC_MAX - 3, 'x') + "?");
  free(h);
}

static void testWrap() {
  static_assert(WRAP_LINES_MAX == 14, "240 chars take at most 14 lines");
  Line lines[WRAP_LINES_MAX + 1];
  // the most a full-length message can grow (160 bytes -> 240 chars) is shown whole
  std::string m;
  while (m.size() + 2 <= WRAP_SRC_MAX) m += "£";
  int n = wrapChecked(m, lines, WRAP_LINES_MAX);
  CHECK(joined(lines, n).size() == 240 && joined(lines, n) == conv(m));
  m.clear();
  while (m.size() + 3 <= WRAP_SRC_MAX) m += "…";
  n = wrapChecked(m, lines, WRAP_LINES_MAX);
  CHECK(joined(lines, n) == conv(m));
  // the most lines a 160-byte message can take: a line broken at a space uses at least 16 chars and the space, at
  // best 5 three-char mappings, a char and the space (12 bytes); the last line before the end needs more than COLS
  // left. So 12 lines like that and a 10-byte end: 13 lines (14 would need 166 bytes). One line less loses text.
  m.clear();
  for (int i = 0; i < 12; i++) m += "£££££a ";
  m += "£££££";
  CHECK(m.size() <= WRAP_SRC_MAX);
  n = wrapChecked(m, lines, WRAP_LINES_MAX);
  CHECK(n == 13 && noSpaces(joined(lines, n)) == noSpaces(conv(m)));
  n = wrapChecked(m, lines, 12);
  CHECK(noSpaces(joined(lines, n)) != noSpaces(conv(m)));
  // a header line: one line, marks gone
  n = wrapChecked("12:00 Zoë [ok]", lines, 1);
  CHECK(n == 1 && strcmp(lines[0].text, "12:00 Zoe [ok]") == 0);
  // an expansion stays with its word when the line breaks at a space
  n = wrapChecked("aaaaaaaaaaaaaaaaaaaaaaaaaaa— bbbb", lines, WRAP_LINES_MAX);   // 27 a's + "--" = 29 chars
  CHECK(n == 2 && strcmp(lines[0].text, "aaaaaaaaaaaaaaaaaaaaaaaaaaa--") == 0 && strcmp(lines[1].text, "bbbb") == 0);
  // as before for long words: with no space in the last 15 columns the line is cut, inside an expansion too
  n = wrapChecked("aaaaaaaaaaaaaaaaaaaaaaaaaaaaa…", lines, WRAP_LINES_MAX);      // 29 a's + "..."
  CHECK(n == 2 && strcmp(lines[1].text, "..") == 0);
  // where a line breaks (as before): at a space past column 15, else cut at COLS
  n = wrapChecked(std::string(15, 'a') + " " + std::string(20, 'b'), lines, WRAP_LINES_MAX);
  CHECK(n == 2 && strcmp(lines[0].text, (std::string(15, 'a') + " " + std::string(14, 'b')).c_str()) == 0);
  n = wrapChecked(std::string(16, 'a') + " " + std::string(20, 'b'), lines, WRAP_LINES_MAX);
  CHECK(n == 2 && lines[0].text == std::string(16, 'a') && lines[1].text == std::string(20, 'b'));
  // longer than a message can be: its first WRAP_SRC_MAX bytes, nothing past the buffers
  m.assign(400, 'x');
  n = wrapChecked(m, lines, WRAP_LINES_MAX);
  CHECK(joined(lines, n) == std::string(WRAP_SRC_MAX, 'x'));
  CHECK(wrapChecked(m, lines, 3) == 3);
  // random messages up to the full length: nothing lost, never more than WRAP_LINES_MAX lines
  int most = 0;
  for (int t = 0; t < 30000; t++) {
    std::string in = randomText(1 + rnd() % WRAP_SRC_MAX);
    n = wrapChecked(in, lines, WRAP_LINES_MAX);
    most = std::max(most, n);
    CHECK(noSpaces(joined(lines, n)) == noSpaces(conv(in)));
  }
  printf("  random messages: up to %d lines (room for %d)\n", most, WRAP_LINES_MAX);
}

// A list row: the right part against the right edge, the left part in what is left, a space apart.
static void testRows() {
  static const char* RIGHT[] = { NULL, "", "5m", "*12", "Zoë’s nœud 🌲", "\U0001F1FA\U0001F1F8", "°°°°°°°°°°°°°°°",
                                 "abcdefghijklmnopqrstuvwxyz0123", "abcdefghijklmnopqrstuvwxyz01234" };
  for (int t = 0; t < 20000; t++) {
    std::string left = randomText(rnd() % 50);
    const char* right = RIGHT[rnd() % (sizeof(RIGHT) / sizeof(RIGHT[0]))];
    char l[COLS + 1 + 8], r[COLS + 1 + 8];
    memset(l, '#', sizeof(l));
    memset(r, '#', sizeof(r));
    char* lh = exactCopy(left);
    char* rh = right ? exactCopy(right) : NULL;
    rowText(l, r, lh, rh);
    for (int i = COLS + 1; i < COLS + 1 + 8; i++) CHECK(l[i] == '#' && r[i] == '#');
    std::string rs = right ? model(right, COLS) : "";
    CHECK(r == rs);
    int rl = (int)rs.size();
    CHECK(l == model(left, COLS - (rl ? rl + 1 : 0)));
    CHECK(!l[0] || !rl || (int)strlen(l) + 1 + rl <= COLS);   // the two never touch
    free(lh);
    free(rh);
  }
  char l[COLS + 1], r[COLS + 1];
  rowText(l, r, "Name", "Zoë’s nœud 🌲");
  CHECK(strcmp(l, "Name") == 0 && strcmp(r, "Zoe's noeud ?") == 0);
  rowText(l, r, "Name", "abcdefghijklmnopqrstuvwxyz01234");   // too long: its first COLS chars, no left part
  CHECK(l[0] == 0 && strcmp(r, "abcdefghijklmnopqrstuvwxyz0123") == 0);
}

// ASCII text (the same in both toAscii()s) breaks into exactly the lines v0.5.0 made.
static void testBreaksAsBefore() {
  struct Case { std::string in; int lines; };
  const Case FIXED[] = {
    { std::string(20, 'a') + " " + std::string(9, 'b') + " ccc", 2 },    // a space at column 30 is a break
    { std::string(20, 'a') + " " + std::string(9, 'b'), 1 },             // exactly COLS chars: one line
    { std::string(25, 'a') + std::string(11, ' ') + "bbbbb", 2 },        // every space after a break is skipped
    { std::string(17, 'a') + " bbbbb " + std::string(10, 'c'), 2 },      // the last space past column 15 wins
    { std::string(31, 'a'), 2 }, { std::string(61, 'a'), 3 }, { "  lead", 1 },
  };
  for (const Case& c : FIXED) {
    Line a[WRAP_LINES_MAX + 1], b[WRAP_LINES_MAX + 1];
    int na = oldWrap(c.in.c_str(), a, 11, 7), nb = wrapChecked(c.in, b, WRAP_LINES_MAX);
    CHECK(na == c.lines && nb == na);
    for (int i = 0; i < na && i < nb; i++) CHECK(strcmp(a[i].text, b[i].text) == 0);
  }
  for (int t = 0; t < 30000; t++) {
    std::string in;
    int bytes = 1 + rnd() % WRAP_SRC_MAX;
    while ((int)in.size() < bytes) {
      int r = rnd() % 10;
      if (r < 2) in += std::string(1 + rnd() % 3, ' ');
      else in += std::string(1 + rnd() % (r < 9 ? 12 : 40), (char)('a' + rnd() % 26));
    }
    in.resize(bytes);
    Line a[12], b[WRAP_LINES_MAX + 1];
    int na = oldWrap(in.c_str(), a, 11, 7), nb = wrapChecked(in, b, WRAP_LINES_MAX);
    bool same = na == nb;
    for (int i = 0; same && i < na; i++) same = strcmp(a[i].text, b[i].text) == 0;
    CHECK(same);
  }
}

int main() {
  if (const char* seed = getenv("SEED")) {   // another seed for a deeper run: SEED=123 ./test/host/run.sh
    rng = (uint32_t)strtoul(seed, NULL, 0);
    if (!rng) rng = 1;
  }
  printf("  seed 0x%08x\n", rng);
  testEveryScalar();
  testDecoderAgainstReference();
  testMalformed();
  testAsciiUnchanged();
  testLanguages();
  testSymbols();
  testTableRows();
  testRangeEdges();
  testInvisibleAndControls();
  testBounds();
  testUnmappedAsBefore();
  testWrap();
  testBreaksAsBefore();
  testRows();
  testSourceLimit();
  if (failures) {
    printf("%d of %ld check(s) failed\n", failures, checks);
    return 1;
  }
  printf("all %ld checks passed\n", checks);
  return 0;
}
