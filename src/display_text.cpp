#include "display_text.h"

#include <string.h>

// What text shows as. Letters lose their marks, language-neutral (ä -> a, not ae), as CLDR's Latin-ASCII transform
// does (unicode-org/cldr, common/transforms/Latin-ASCII.xml, release-47); symbols get their usual ASCII spelling.
// The letter tables are derived from that CLDR data: Copyright © 2004-2025 Unicode, Inc., under the Unicode License
// v3 (SPDX-License-Identifier: Unicode-3.0); its notice is in LICENSE-UNICODE.
// Where these tables differ from CLDR, on purpose:
//  - em dash and horizontal bar -> "--", not "-": phones turn a typed "--" into an em dash;
//  - low-9 quotes („ ‚) -> " and ', not ,, and ,: they open a quote;
//  - × -> x, not *: "1920x1080", "2x";
//  - soft hyphen -> nothing, not "-": it only shows at a line break, and lines here never break there;
//  - ¼ ½ ¾ -> .25 .5 .75: CLDR's " 1/2" is 4 chars, and "1/2" alone would make "1½" read as "11/2";
//  - º (ordinal) -> o even where it is typed for a degree sign ("25ºC" -> "25oC"): "deg" would make "1º" "1deg";
//  - added where CLDR has nothing: ¢ ¥ £ € ° µ ª º · ´ ¦ and their fullwidth forms, bullets, arrows, ≤ ≥ ≠ ≈ ∼ ∗, ‽,
//    ℠ ™, subscript digits,
//    superscript digits and signs (^2, one '^' per run: "10^12", not "1012"),
//    the zero-width space (a space), and a flag (a pair of regional indicators) as its letters in brackets, "[DE]",
//    as screens without a flag font show it.
// No code point shows as more than 3 chars, and a flag (8 bytes) as 4, which is what ASCII_MAX in the header relies on.

// U+00A0..U+024F (Latin-1 Supplement, Latin Extended-A and -B): the one char each shows as. '_' = something else,
// looked up further down: several chars, nothing, or no ASCII form ('?').
static const char LATIN[] =
    " !c__Y|___a_____"   // 00A0  NBSP ¡ ¢ £ ¤ ¥ ¦ § ¨ © ª « ¬ SHY ® ¯
    "____'u_.__o____?"   // 00B0  ° ± ² ³ ´ µ ¶ · ¸ ¹ º » ¼ ½ ¾ ¿
    "AAAAAA_CEEEEIIII"   // 00C0  À Á Â Ã Ä Å Æ Ç È É Ê Ë Ì Í Î Ï
    "DNOOOOOxOUUUUY__"   // 00D0  Ð Ñ Ò Ó Ô Õ Ö × Ø Ù Ú Û Ü Ý Þ ß
    "aaaaaa_ceeeeiiii"   // 00E0  à á â ã ä å æ ç è é ê ë ì í î ï
    "dnooooo/ouuuuy_y"   // 00F0  ð ñ ò ó ô õ ö ÷ ø ù ú û ü ý þ ÿ
    "AaAaAaCcCcCcCcDd"   // 0100  Ā ā Ă ă Ą ą Ć ć Ĉ ĉ Ċ ċ Č č Ď ď
    "DdEeEeEeEeEeGgGg"   // 0110  Đ đ Ē ē Ĕ ĕ Ė ė Ę ę Ě ě Ĝ ĝ Ğ ğ
    "GgGgHhHhIiIiIiIi"   // 0120  Ġ ġ Ģ ģ Ĥ ĥ Ħ ħ Ĩ ĩ Ī ī Ĭ ĭ Į į
    "Ii__JjKkqLlLlLlL"   // 0130  İ ı Ĳ ĳ Ĵ ĵ Ķ ķ ĸ Ĺ ĺ Ļ ļ Ľ ľ Ŀ
    "lLlNnNnNn_NnOoOo"   // 0140  ŀ Ł ł Ń ń Ņ ņ Ň ň ŉ Ŋ ŋ Ō ō Ŏ ŏ
    "Oo__RrRrRrSsSsSs"   // 0150  Ő ő Œ œ Ŕ ŕ Ŗ ŗ Ř ř Ś ś Ŝ ŝ Ş ş
    "SsTtTtTtUuUuUuUu"   // 0160  Š š Ţ ţ Ť ť Ŧ ŧ Ũ ũ Ū ū Ŭ ŭ Ů ů
    "UuUuWwYyYZzZzZzs"   // 0170  Ű ű Ų ų Ŵ ŵ Ŷ ŷ Ÿ Ź ź Ż ż Ž ž ſ
    "bBBb___CcDDDd___"   // 0180  ƀ Ɓ Ƃ ƃ Ƅ ƅ Ɔ Ƈ ƈ Ɖ Ɗ Ƌ ƌ ƍ Ǝ Ə
    "EFfG__IIKkl__Nn_"   // 0190  Ɛ Ƒ ƒ Ɠ Ɣ ƕ Ɩ Ɨ Ƙ ƙ ƚ ƛ Ɯ Ɲ ƞ Ɵ
    "Oo__Pp_____tTtTU"   // 01A0  Ơ ơ Ƣ ƣ Ƥ ƥ Ʀ Ƨ ƨ Ʃ ƪ ƫ Ƭ ƭ Ʈ Ư
    "u_VYyZz_________"   // 01B0  ư Ʊ Ʋ Ƴ ƴ Ƶ ƶ Ʒ Ƹ ƹ ƺ ƻ Ƽ ƽ ƾ ƿ
    "_____________AaI"   // 01C0  ǀ ǁ ǂ ǃ Ǆ ǅ ǆ Ǉ ǈ ǉ Ǌ ǋ ǌ Ǎ ǎ Ǐ
    "iOoUuUuUuUuUu_Aa"   // 01D0  ǐ Ǒ ǒ Ǔ ǔ Ǖ ǖ Ǘ ǘ Ǚ ǚ Ǜ ǜ ǝ Ǟ ǟ
    "Aa__GgGgKkOoOo__"   // 01E0  Ǡ ǡ Ǣ ǣ Ǥ ǥ Ǧ ǧ Ǩ ǩ Ǫ ǫ Ǭ ǭ Ǯ ǯ
    "j___Gg__NnAa__Oo"   // 01F0  ǰ Ǳ ǲ ǳ Ǵ ǵ Ƕ Ƿ Ǹ ǹ Ǻ ǻ Ǽ ǽ Ǿ ǿ
    "AaAaEeEeIiIiOoOo"   // 0200  Ȁ ȁ Ȃ ȃ Ȅ ȅ Ȇ ȇ Ȉ ȉ Ȋ ȋ Ȍ ȍ Ȏ ȏ
    "RrRrUuUuSsTt__Hh"   // 0210  Ȑ ȑ Ȓ ȓ Ȕ ȕ Ȗ ȗ Ș ș Ț ț Ȝ ȝ Ȟ ȟ
    "_d__ZzAaEeOoOoOo"   // 0220  Ƞ ȡ Ȣ ȣ Ȥ ȥ Ȧ ȧ Ȩ ȩ Ȫ ȫ Ȭ ȭ Ȯ ȯ
    "OoYylntj__ACcLTs"   // 0230  Ȱ ȱ Ȳ ȳ ȴ ȵ ȶ ȷ ȸ ȹ Ⱥ Ȼ ȼ Ƚ Ⱦ ȿ
    "z__BU_EeJj__RrYy";  // 0240  ɀ Ɂ ɂ Ƀ Ʉ Ʌ Ɇ ɇ Ɉ ɉ Ɋ ɋ Ɍ ɍ Ɏ ɏ
static_assert(sizeof(LATIN) == 0x250 - 0xA0 + 1, "one char per code point");

// U+1E00..U+1EFF (Latin Extended Additional: Vietnamese, Welsh, ...), the same way.
static const char LATIN_ADDITIONAL[] =
    "AaBbBbBbCcDdDdDd"   // 1E00  Ḁ ḁ Ḃ ḃ Ḅ ḅ Ḇ ḇ Ḉ ḉ Ḋ ḋ Ḍ ḍ Ḏ ḏ
    "DdDdEeEeEeEeEeFf"   // 1E10  Ḑ ḑ Ḓ ḓ Ḕ ḕ Ḗ ḗ Ḙ ḙ Ḛ ḛ Ḝ ḝ Ḟ ḟ
    "GgHhHhHhHhHhIiIi"   // 1E20  Ḡ ḡ Ḣ ḣ Ḥ ḥ Ḧ ḧ Ḩ ḩ Ḫ ḫ Ḭ ḭ Ḯ ḯ
    "KkKkKkLlLlLlLlMm"   // 1E30  Ḱ ḱ Ḳ ḳ Ḵ ḵ Ḷ ḷ Ḹ ḹ Ḻ ḻ Ḽ ḽ Ḿ ḿ
    "MmMmNnNnNnNnOoOo"   // 1E40  Ṁ ṁ Ṃ ṃ Ṅ ṅ Ṇ ṇ Ṉ ṉ Ṋ ṋ Ṍ ṍ Ṏ ṏ
    "OoOoPpPpRrRrRrRr"   // 1E50  Ṑ ṑ Ṓ ṓ Ṕ ṕ Ṗ ṗ Ṙ ṙ Ṛ ṛ Ṝ ṝ Ṟ ṟ
    "SsSsSsSsSsTtTtTt"   // 1E60  Ṡ ṡ Ṣ ṣ Ṥ ṥ Ṧ ṧ Ṩ ṩ Ṫ ṫ Ṭ ṭ Ṯ ṯ
    "TtUuUuUuUuUuVvVv"   // 1E70  Ṱ ṱ Ṳ ṳ Ṵ ṵ Ṷ ṷ Ṹ ṹ Ṻ ṻ Ṽ ṽ Ṿ ṿ
    "WwWwWwWwWwXxXxYy"   // 1E80  Ẁ ẁ Ẃ ẃ Ẅ ẅ Ẇ ẇ Ẉ ẉ Ẋ ẋ Ẍ ẍ Ẏ ẏ
    "ZzZzZzhtwyasss__"   // 1E90  Ẑ ẑ Ẓ ẓ Ẕ ẕ ẖ ẗ ẘ ẙ ẚ ẛ ẜ ẝ ẞ ẟ
    "AaAaAaAaAaAaAaAa"   // 1EA0  Ạ ạ Ả ả Ấ ấ Ầ ầ Ẩ ẩ Ẫ ẫ Ậ ậ Ắ ắ
    "AaAaAaAaEeEeEeEe"   // 1EB0  Ằ ằ Ẳ ẳ Ẵ ẵ Ặ ặ Ẹ ẹ Ẻ ẻ Ẽ ẽ Ế ế
    "EeEeEeEeIiIiOoOo"   // 1EC0  Ề ề Ể ể Ễ ễ Ệ ệ Ỉ ỉ Ị ị Ọ ọ Ỏ ỏ
    "OoOoOoOoOoOoOoOo"   // 1ED0  Ố ố Ồ ồ Ổ ổ Ỗ ỗ Ộ ộ Ớ ớ Ờ ờ Ở ở
    "OoOoUuUuUuUuUuUu"   // 1EE0  Ỡ ỡ Ợ ợ Ụ ụ Ủ ủ Ứ ứ Ừ ừ Ử ử Ữ ữ
    "UuYyYyYyYy__VvYy";  // 1EF0  Ự ự Ỳ ỳ Ỵ ỵ Ỷ ỷ Ỹ ỹ Ỻ ỻ Ỽ ỽ Ỿ ỿ
static_assert(sizeof(LATIN_ADDITIONAL) == 0x100 + 1, "one char per code point");

// Everything else with an ASCII form of its own.
struct Spelling { uint16_t cp; char text[4]; };
static const Spelling SPELLINGS[] = {
  // Latin letters and signs of more than one char
  { 0x00A3, "GBP" }, { 0x00A9, "(C)" }, { 0x00AB, "<<" }, { 0x00AE, "(R)" }, { 0x00B0, "deg" }, { 0x00B1, "+/-" },
  { 0x00BB, ">>" }, { 0x00BC, ".25" }, { 0x00BD, ".5" },
  { 0x00BE, ".75" }, { 0x00C6, "AE" }, { 0x00DE, "TH" }, { 0x00DF, "ss" }, { 0x00E6, "ae" }, { 0x00FE, "th" },
  { 0x0132, "IJ" }, { 0x0133, "ij" }, { 0x0149, "'n" }, { 0x0152, "OE" }, { 0x0153, "oe" }, { 0x0195, "hv" },
  { 0x01A2, "OI" }, { 0x01A3, "oi" }, { 0x01C4, "DZ" }, { 0x01C5, "Dz" }, { 0x01C6, "dz" }, { 0x01C7, "LJ" },
  { 0x01C8, "Lj" }, { 0x01C9, "lj" }, { 0x01CA, "NJ" }, { 0x01CB, "Nj" }, { 0x01CC, "nj" }, { 0x01E2, "AE" },
  { 0x01E3, "ae" }, { 0x01F1, "DZ" }, { 0x01F2, "Dz" }, { 0x01F3, "dz" }, { 0x01FC, "AE" }, { 0x01FD, "ae" },
  { 0x0238, "db" }, { 0x0239, "qp" }, { 0x1E9E, "SS" }, { 0x1EFA, "LL" }, { 0x1EFB, "ll" },
  // one-to-one canonical equivalents (Greek punctuation and accents, the Kelvin and Angstrom signs): as what they
  // decompose to, so composed and decomposed text show alike
  { 0x0374, "'" }, { 0x037E, ";" }, { 0x0387, "." }, { 0x1FEF, "`" }, { 0x1FFD, "'" }, { 0x212A, "K" },
  { 0x212B, "A" },
  // modifier letters used as quotes and accents
  { 0x02B9, "'" }, { 0x02BA, "\"" }, { 0x02BB, "'" }, { 0x02BC, "'" }, { 0x02BD, "'" }, { 0x02C6, "^" },
  { 0x02C8, "'" }, { 0x02CB, "`" }, { 0x02D0, ":" }, { 0x02DC, "~" },
  // punctuation: what phones' "smart punctuation" makes of ' " -- ...
  { 0x2010, "-" }, { 0x2011, "-" }, { 0x2012, "-" }, { 0x2013, "-" }, { 0x2014, "--" }, { 0x2015, "--" },
  { 0x2016, "||" }, { 0x2018, "'" }, { 0x2019, "'" }, { 0x201A, "'" }, { 0x201B, "'" }, { 0x201C, "\"" },
  { 0x201D, "\"" }, { 0x201E, "\"" }, { 0x201F, "\"" }, { 0x2022, "*" }, { 0x2024, "." }, { 0x2025, ".." },
  { 0x2026, "..." }, { 0x2032, "'" }, { 0x2033, "\"" }, { 0x2039, "<" }, { 0x203A, ">" }, { 0x203C, "!!" },
  { 0x203D, "?!" }, { 0x2044, "/" }, { 0x2047, "??" }, { 0x2048, "?!" }, { 0x2049, "!?" }, { 0x204E, "*" },
  // signs, arrows, maths
  { 0x20AC, "EUR" }, { 0x2116, "No" }, { 0x2120, "SM" }, { 0x2122, "TM" }, { 0x2139, "i" }, { 0x2190, "<-" },
  { 0x2191, "^" }, { 0x2192, "->" }, { 0x2193, "v" }, { 0x2194, "<->" }, { 0x21D0, "<=" }, { 0x21D2, "=>" },
  { 0x21D4, "<=>" }, { 0x2212, "-" }, { 0x2215, "/" }, { 0x2217, "*" }, { 0x223C, "~" }, { 0x2248, "~" },
  { 0x2260, "!=" }, { 0x2264, "<=" }, { 0x2265, ">=" }, { 0x226A, "<<" }, { 0x226B, ">>" },
  // ligatures (text copied from PDFs)
  { 0xFB00, "ff" }, { 0xFB01, "fi" }, { 0xFB02, "fl" }, { 0xFB03, "ffi" }, { 0xFB04, "ffl" }, { 0xFB05, "st" },
  { 0xFB06, "st" },
  // fullwidth signs, as their usual forms are
  { 0xFFE0, "c" }, { 0xFFE1, "GBP" }, { 0xFFE4, "|" }, { 0xFFE5, "Y" },
};

struct Range { uint32_t lo, hi; };

// Shown as nothing: combining marks (so "e" + U+0301 shows as "e", like é), the soft hyphen, joiners and other
// invisible format characters (direction marks, invisible operators, the byte order mark), variation selectors, emoji
// skin tones and tags. An emoji with them stays one '?'.
// Not here, so they stay visible as '?':
//  - overlays (combining class 1: strokes, slashes, rings drawn through the char, U+0334..U+0338, U+1ABE,
//    U+20D2..U+20D3, U+20D8..U+20DA, U+20E5..U+20E6, U+20EA..U+20EB) and the enclosing circle backslash (U+20E0):
//    they change what the char means ("=" + U+0338 is ≠, a struck-through price); other frames are decoration;
//  - embeddings, overrides and isolates (U+202A..U+202E, U+2066..U+2069): other screens show the text reordered.
static const Range NOTHING[] = {
  { 0x00AD, 0x00AD }, { 0x0300, 0x0333 }, { 0x0339, 0x036F }, { 0x061C, 0x061C }, { 0x1AB0, 0x1ABD },
  { 0x1ABF, 0x1AFF }, { 0x1DC0, 0x1DFF }, { 0x200C, 0x200F }, { 0x2060, 0x2064 }, { 0x206A, 0x206F },
  { 0x20D0, 0x20D1 }, { 0x20D4, 0x20D7 }, { 0x20DB, 0x20DF }, { 0x20E1, 0x20E4 }, { 0x20E7, 0x20E9 },
  { 0x20EC, 0x20FF }, { 0xFE00, 0xFE0F }, { 0xFE20, 0xFE2F }, { 0xFEFF, 0xFEFF }, { 0x1F3FB, 0x1F3FF },
  { 0xE0000, 0xE007F }, { 0xE0100, 0xE01EF },
};

// Shown as one space: the other space separators (NBSP is in LATIN), the zero-width space (a word break, so it
// splits words as a space does), and the line and paragraph separators.
static const Range SPACES[] = {
  { 0x1680, 0x1680 }, { 0x2000, 0x200B }, { 0x2028, 0x2029 }, { 0x202F, 0x202F }, { 0x205F, 0x205F },
  { 0x3000, 0x3000 },
};

static bool regional(int32_t cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }

static char cell(const char* table, uint32_t i) { return table[i] == '_' ? 0 : table[i]; }

// Superscript digits and signs show as '^' and the char (10³ -> 10^3). toAscii() writes the '^' only at the start of a
// run, so 10¹² is 10^12 and 10⁻³ is 10^-3.
static char superscript(uint32_t c) {
  if (c == 0x00B9) return '1';
  if (c == 0x00B2 || c == 0x00B3) return (char)('2' + c - 0x00B2);
  if (c == 0x2070 || (c >= 0x2074 && c <= 0x2079)) return (char)('0' + c - 0x2070);
  if (c == 0x207A) return '+';
  if (c == 0x207B) return '-';
  return 0;
}

static bool inRanges(const Range* r, int n, uint32_t c) {
  for (int i = 0; i < n; i++)
    if (c >= r[i].lo && c <= r[i].hi) return true;
  return false;
}

const char* translit(int32_t cp, char buf[4]) {
  if (cp < 0) return NULL;
  uint32_t c = (uint32_t)cp;
  char one = 0;   // the one char it shows as, when that is all
  if (c < 0x20) one = ' ';   // controls show as spaces, as before
  else if (c < 0x80) one = (char)c;
  else if (c < 0xA0) one = ' ';   // C1 controls, like C0 ones
  else if (c < 0x250) one = cell(LATIN, c - 0xA0);
  else if (c >= 0x1E00 && c <= 0x1EFF) one = cell(LATIN_ADDITIONAL, c - 0x1E00);
  else if (c >= 0x2080 && c <= 0x2089) one = (char)('0' + c - 0x2080);   // subscript digits: CO2
  else if (c >= 0xFF01 && c <= 0xFF5E) one = (char)(c - 0xFEE0);         // fullwidth ASCII
  if (one) {
    buf[0] = one;
    buf[1] = 0;
    return buf;
  }
  if (char sup = superscript(c)) {
    buf[0] = '^';
    buf[1] = sup;
    buf[2] = 0;
    return buf;
  }
  if (inRanges(NOTHING, sizeof(NOTHING) / sizeof(NOTHING[0]), c)) return "";
  if (inRanges(SPACES, sizeof(SPACES) / sizeof(SPACES[0]), c)) return " ";
  for (size_t i = 0; i < sizeof(SPELLINGS) / sizeof(SPELLINGS[0]); i++)
    if (SPELLINGS[i].cp == c) return SPELLINGS[i].text;
  return NULL;
}

// Strict UTF-8 (Unicode 3.9, Table 3-7). An ill-formed piece is the longest start of a well-formed sequence there
// is, or one byte: what U+FFFD substitution of maximal subparts replaces, so each shows as one '?'.
int utf8Next(const uint8_t* p, int avail, int32_t* cp) {
  uint8_t b0 = p[0];
  if (b0 < 0x80) {
    *cp = b0;
    return 1;
  }
  int need;
  uint32_t c;
  uint8_t lo = 0x80, hi = 0xBF;   // the second byte's range is narrower after E0, ED, F0 and F4
  if (b0 >= 0xC2 && b0 <= 0xDF) {
    need = 1;
    c = b0 & 0x1F;
  } else if (b0 >= 0xE0 && b0 <= 0xEF) {
    need = 2;
    c = b0 & 0x0F;
    if (b0 == 0xE0) lo = 0xA0;   // overlong
    if (b0 == 0xED) hi = 0x9F;   // UTF-16 surrogates
  } else if (b0 >= 0xF0 && b0 <= 0xF4) {
    need = 3;
    c = b0 & 0x07;
    if (b0 == 0xF0) lo = 0x90;   // overlong
    if (b0 == 0xF4) hi = 0x8F;   // past U+10FFFF
  } else {
    *cp = -1;   // a continuation byte, C0, C1 or F5..FF: never a start
    return 1;
  }
  int i = 1;
  for (; i <= need; i++) {
    uint8_t b = i < avail ? p[i] : 0;   // a NUL (or the end) fails the range check: nothing past either is read
    if (b < lo || b > hi) {
      *cp = -1;
      return i;
    }
    lo = 0x80;
    hi = 0xBF;
    c = (c << 6) | (b & 0x3F);
  }
  *cp = (int32_t)c;
  return i;
}

void toAscii(char* dest, const char* src, int max_len, int src_max) {
  int n = 0, left = src_max;
  bool sup_run = false;   // the code point before was a superscript
  const uint8_t* p = (const uint8_t*)src;
  while (left > 0 && *p && n < max_len) {
    int32_t cp;
    int used = utf8Next(p, left, &cp);
    p += used;
    left -= used;
    char buf[5];
    const char* s = translit(cp, buf);
    if (!s) s = "?";
    if (regional(cp)) {   // a flag is a pair of them; one alone stays '?'
      int32_t next = -1;
      int next_used = left > 0 && *p ? utf8Next(p, left, &next) : 0;
      if (regional(next)) {
        buf[0] = '[';
        buf[1] = (char)('A' + cp - 0x1F1E6);
        buf[2] = (char)('A' + next - 0x1F1E6);
        buf[3] = ']';
        buf[4] = 0;
        s = buf;
        p += next_used;
        left -= next_used;
      }
    }
    bool sup = cp > 0 && superscript((uint32_t)cp);
    if (sup && sup_run) s++;   // one '^' per run
    int len = strlen(s);
    if (n + len > max_len) break;   // whole or not at all
    memcpy(dest + n, s, len);
    n += len;
    sup_run = sup;
  }
  dest[n] = 0;
}

void rowText(char* l, char* r, const char* left, const char* right) {
  toAscii(r, right ? right : "", COLS);
  int right_len = strlen(r);
  toAscii(l, left, COLS - (right_len ? right_len + 1 : 0));
}

int wrapText(const char* src, Line out[], int max, uint16_t color) {
  char s[ASCII_MAX(WRAP_SRC_MAX) + 1];
  toAscii(s, src, ASCII_MAX(WRAP_SRC_MAX), WRAP_SRC_MAX);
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
