#include "ui.h"
#include "target.h"
#include "chat_client.h"
#include "wardrive.h"
#include "confirm.h"

const uint8_t BRIGHTNESS_LEVELS[4] = { 32, 80, 160, 255 };
const uint16_t SCREEN_OFF_SECS[6] = { 15, 30, 60, 120, 300, 0 };

M5Canvas canvas(&M5Cardputer.Display);

const Theme THEMES[] = {   // name fits "Colours < ... >"; dim keeps ~3:1 contrast against bg
  { "Amber",    0x0000, 0xFCA0, 0x7A40, 0xF986 },   // #FF9500 / #7A4800 / #FF3030 on black: pager, plasma
  { "Green",    0x0000, 0x37EC, 0x1BC6, 0xF986 },   // #33FF66 / #1A7A33: green phosphor terminal
  { "VFD",      0x0000, 0x479A, 0x1B6C, 0xFA8A },   // #40F0D0 / #1A6E60: Hi-Fi vacuum fluorescent display
  { "Red",      0x0000, 0xF943, 0xB101, 0xFFFF },   // #FF2A1A / #B0200E, white alert: LED, night vision
  { "Blue LCD", 0x08EC, 0xEF9F, 0x6C17, 0xFB0C },   // #E8F0FF / #6A80B8 on #0A1E60: backlit ham radio LCD
  { "LCD",      0xADD2, 0x1922, 0x52E8, 0x8082 },   // #1C2414 / #505E44 on #A8B890: reflective pager LCD
  { "Paper",    0xFFFF, 0x0000, 0x8410, 0xD000 },   // black / #808080 / #D00000 on white
};
const int NUM_THEMES = sizeof(THEMES) / sizeof(THEMES[0]);
const Theme* theme = &THEMES[0];

void themeApply() { theme = &THEMES[prefs.theme < NUM_THEMES ? prefs.theme : 0]; }

static enum { DISP_ON, DISP_DIM, DISP_OFF } disp = DISP_ON;
static uint32_t last_activity = 0, last_tick = 0, last_batt_read = 0;
static uint32_t seen_added = 0, seen_seq = 0;
static bool dirty = true;
static char toast_text[COLS + 1];
static uint32_t toast_until = 0;
static uint8_t batt_pct = 0;

// ---------------------------------------------------------------- primitives

// Status bar: title (11 chars) | unread | GPS | signal | battery | clock, with thin dividers between the right-hand
// groups. x: title 2-89, unread 92-115, GPS 118-124, signal 129-144, battery 151-190, clock 197-236.
// While something isn't being saved (storeNotSaving: the boot toast says what), the title's last cell is a "!".
// No charging mark: the charger's status pins aren't wired to the ESP32, and the battery voltage can't tell.
void drawStatus(const char* title) {
  canvas.fillRect(0, 0, SCR_W, ROW_H, C_FG);
  canvas.setTextColor(C_BG);
  bool not_saving = storeNotSaving()[0] != 0;
  char t[12];
  toAscii(t, title, not_saving ? 10 : 11);
  canvas.drawString(t, 2, 0);
  if (not_saving) {
    canvas.setTextColor(C_ALERT);
    canvas.drawString("!", 82, 0);
    canvas.setTextColor(C_BG);
  }

  int unread = 0;
  for (int i = 0; i < msgCount(); i++) unread += msgAt(i)->unread;
  if (unread) {
    char u[6];
    snprintf(u, sizeof(u), "*%d", unread > 99 ? 99 : unread);
    canvas.drawString(u, 92, 0);
  }

  // GPS fully on (location mode or the wardrive logger): a map pin, filled once it has a current fix
  if (prefs.gps == GPS_MODE_LOC || wd.on) {
    bool fix = gps_pos.at && millis() - gps_pos_ms < (wd.on ? 5000UL : 900000UL);
    if (fix) {
      canvas.fillCircle(121, 5, 3, C_BG);
      canvas.fillTriangle(118, 6, 124, 6, 121, 13, C_BG);
      canvas.drawPixel(121, 5, C_FG);
    } else {
      canvas.drawCircle(121, 5, 3, C_BG);
      canvas.drawLine(118, 7, 121, 13, C_BG);
      canvas.drawLine(124, 7, 121, 13, C_BG);
    }
  }

  // RSSI of the last packet heard, as 4 bars
  int bars = 0;
  if (radio_ok && radio_driver.getPacketsRecv() > 0) {
    float rssi = radio_driver.getLastRSSI();
    bars = rssi >= -90 ? 4 : rssi >= -100 ? 3 : rssi >= -110 ? 2 : rssi >= -120 ? 1 : 0;
  }
  for (int b = 0; b < 4; b++) {
    int h = 3 + b * 3;
    if (b < bars) canvas.fillRect(129 + b * 4, 14 - h, 3, h, C_BG);
    else canvas.fillRect(129 + b * 4, 13, 3, 1, C_BG);
  }
  canvas.drawFastVLine(149, 3, 10, C_BG);

  char s[12];
  snprintf(s, sizeof(s), "%d%%", batt_pct);
  canvas.setTextColor(batt_pct <= 10 ? C_ALERT : C_BG);
  canvas.drawString(s, 191 - 8 * strlen(s), 0);
  canvas.drawFastVLine(192, 3, 10, C_BG);

  canvas.setTextColor(C_BG);
  if (client.clockSynced()) fmtTime(s, client.now()); else strcpy(s, "--:--");
  canvas.drawString(s, 197, 0);
}

void drawHints(const char* hints) {
  canvas.drawFastHLine(0, HINT_Y - 2, SCR_W, C_DIM);
  if (toast_until && (int32_t)(millis() - toast_until) < 0) {
    canvas.fillRect(0, HINT_Y, SCR_W, ROW_H, C_FG);
    canvas.setTextColor(C_BG);
    canvas.drawString(toast_text, 0, HINT_Y);
  } else {
    canvas.setTextColor(C_DIM);
    canvas.drawString(hints, 0, HINT_Y);
  }
}

void drawRow(int row, bool sel, const char* left, const char* right, uint16_t color) {
  int y = BODY_Y + row * ROW_H;
  if (sel) canvas.fillRect(0, y, SCR_W, ROW_H, color);
  canvas.setTextColor(sel ? C_BG : color);
  int right_len = right ? strlen(right) : 0;
  char l[COLS + 1];
  toAscii(l, left, COLS - (right_len ? right_len + 1 : 0));
  canvas.drawString(l, 0, y);
  if (right_len) canvas.drawString(right, SCR_W - right_len * 8, y);
}

void listMove(int& sel, int& top, int count, const Key& k) {
  if (count == 0) { sel = top = 0; return; }
  if (k.code == K_UP) sel = (sel + count - 1) % count;
  if (k.code == K_DOWN) sel = (sel + 1) % count;
  if (sel >= count) sel = count - 1;
  if (sel < top) top = sel;
  if (sel >= top + BODY_ROWS) top = sel - BODY_ROWS + 1;
}

bool editText(char* buf, int max_len, const Key& k) {
  int len = strlen(buf);
  if (k.code == K_DEL && len > 0) {
    buf[len - 1] = 0;
    return true;
  }
  if (k.code == K_CHAR && len < max_len && k.ch >= ' ' && k.ch <= '~') {
    buf[len] = k.ch;
    buf[len + 1] = 0;
    return true;
  }
  return false;
}

// Compose text, hard-wrapped at COLS-1 chars after a ">" marker ("<" when earlier lines are scrolled off).
int inputRows(const char* buf, int max_rows) {
  return min((int)strlen(buf) / (COLS - 1) + 1, max_rows);   // +1: the cursor needs a cell
}

void drawInput(int row, const char* buf, int rows) {
  const int per = COLS - 1;
  int len = strlen(buf);
  int first = max(0, len / per + 1 - rows);   // first wrapped line shown, keeps the cursor in view
  canvas.setTextColor(C_FG);
  canvas.drawString(first ? "<" : ">", 0, BODY_Y + row * ROW_H);
  for (int r = 0; r < rows && (first + r) * per <= len; r++) {
    char line[COLS];
    StrHelper::strncpy(line, buf + (first + r) * per, per + 1);
    canvas.drawString(line, 8, BODY_Y + (row + r) * ROW_H);
  }
  int cx = 8 + (len % per) * 8, cy = BODY_Y + (row + len / per - first) * ROW_H;
  if ((millis() / 500) & 1) canvas.fillRect(cx, cy + 13, 7, 2, C_FG);
}

void toast(const char* text) {
  toAscii(toast_text, text, COLS);
  toast_until = millis() + 3000;
  dirty = true;
}

void fmtTime(char* dest, uint32_t ts) {
  int32_t t = (int32_t)(ts % 86400) + prefs.tz_hours * 3600;
  t = (t + 86400) % 86400;
  sprintf(dest, "%02d:%02d", (int)(t / 3600), (int)(t / 60 % 60));
}

void fmtAge(char* dest, uint32_t ts) {
  uint32_t now = client.now();
  uint32_t secs = now > ts ? now - ts : 0;
  if (ts == 0) strcpy(dest, "-");
  else if (secs < 60) strcpy(dest, "now");
  else if (secs < 3600) sprintf(dest, "%um", (unsigned)(secs / 60));
  else if (secs < 86400) sprintf(dest, "%uh", (unsigned)(secs / 3600));
  else sprintf(dest, "%ud", (unsigned)(secs / 86400));
}

// The 8x16 font is ASCII only: show each UTF-8 sequence (emoji etc.) as a single '?'.
void toAscii(char* dest, const char* src, int max_len) {
  int n = 0;
  for (const uint8_t* p = (const uint8_t*)src; *p && n < max_len; p++) {
    if (*p < 0x80) dest[n++] = (*p < ' ') ? ' ' : *p;
    else if ((*p & 0xC0) == 0xC0) dest[n++] = '?';   // lead byte; continuation bytes are skipped
  }
  dest[n] = 0;
}

// ---------------------------------------------------------------- input

// Maps Cardputer keys to UI keys. Arrows are Fn + ; . , /  and ` is Esc (back).
static bool readKey(Key& k) {
  static char prev_word[8];
  static Key held;
  static uint32_t held_since = 0, last_repeat = 0;
  auto& kb = M5Cardputer.Keyboard;

  if (kb.isChange()) {
    auto& ks = kb.keysState();
    k = { K_NONE, 0, ks.fn };
    if (ks.enter) k.code = K_ENTER;
    else if (ks.del) k.code = K_DEL;
    else if (ks.tab) k.code = K_TAB;
    else {
      // newest printable key = one that wasn't down before (handles typing rollover)
      for (char c : ks.word) {
        if (!strchr(prev_word, c)) { k.ch = c; break; }
      }
      if (k.ch) {
        k.code = K_CHAR;
        if (k.ch == '`') k.code = K_BACK;
        else if (ks.fn && k.ch == ';') k.code = K_UP;
        else if (ks.fn && k.ch == '.') k.code = K_DOWN;
        else if (ks.fn && k.ch == ',') k.code = K_LEFT;
        else if (ks.fn && k.ch == '/') k.code = K_RIGHT;
      }
    }
    int n = 0;
    for (char c : ks.word) if (n < (int)sizeof(prev_word) - 1) prev_word[n++] = c;
    prev_word[n] = 0;

    held = k;
    held_since = last_repeat = millis();
    return k.code != K_NONE;
  }

  // auto-repeat for delete and arrows
  bool repeatable = held.code == K_DEL || (held.code >= K_UP && held.code <= K_RIGHT);
  uint32_t t = millis();
  if (repeatable && kb.isPressed() && t - held_since > 400 && t - last_repeat > 70) {
    last_repeat = t;
    k = held;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- display power

static void setDisplay(int state) {
  if (state == disp) return;
  if (state == DISP_OFF) {
    M5Cardputer.Display.setBrightness(0);
    M5Cardputer.Display.sleep();
    setCpuFrequencyMhz(80);
  } else {
    if (disp == DISP_OFF) {
      setCpuFrequencyMhz(240);
      M5Cardputer.Display.wakeup();
      dirty = true;
    }
    uint8_t b = BRIGHTNESS_LEVELS[prefs.brightness];
    M5Cardputer.Display.setBrightness(state == DISP_DIM ? b / 4 + 1 : b);
  }
  disp = (decltype(disp))state;
}

static void wake() {
  last_activity = millis();
  setDisplay(DISP_ON);
}

void applyBrightness() {
  disp = DISP_DIM;   // force a re-apply
  setDisplay(DISP_ON);
}

static void powerTick() {
  uint32_t secs = SCREEN_OFF_SECS[prefs.screen_off];
  if (secs == 0) return;
  uint32_t idle = millis() - last_activity;
  if (idle > secs * 1000) setDisplay(DISP_OFF);
  else if (idle > secs * 500) setDisplay(DISP_DIM);
}

// ---------------------------------------------------------------- battery and power off

// Every 10 s: warn at 10 % and 5 % (once each, until it's charged past 20 %), power off after 30 s under
// BATT_EMPTY_MV. Readings under 2.5 V mean no battery is measured (on USB with the switch off): ignored.
static void batteryCheck() {
  static uint8_t warned = 0, low_reads = 0;
  int mv = board.getBattMilliVolts();
  batt_pct = board.battPercent();

  if (mv > 2500 && mv < BATT_EMPTY_MV) {
    if (++low_reads >= 3) powerOffScreen(true);
  } else {
    low_reads = 0;
  }
  if (mv <= 2500) return;
  if (batt_pct > 20) warned = 0;
  uint8_t level = batt_pct <= 5 ? 2 : batt_pct <= 10 ? 1 : 0;
  if (level > warned) {
    warned = level;
    char s[COLS + 1];
    snprintf(s, sizeof(s), level == 2 ? "Battery %d%%: charge now" : "Battery low: %d%%", batt_pct);
    toast(s);
    if (prefs.beep) M5Cardputer.Speaker.tone(1400, 150);
    wake();
  }
}

void powerOffScreen(bool empty) {
  M5Cardputer.Display.wakeup();
  M5Cardputer.Display.setBrightness(BRIGHTNESS_LEVELS[prefs.brightness]);
  M5Cardputer.Display.fillScreen(C_BG);
  M5Cardputer.Display.setFont(&fonts::AsciiFont8x16);
  M5Cardputer.Display.setTextColor(empty ? C_ALERT : C_FG, C_BG);
  M5Cardputer.Display.drawString(empty ? "Battery empty" : "Powering off", 8, 40);
  M5Cardputer.Display.setTextColor(C_DIM, C_BG);
  M5Cardputer.Display.drawString(empty ? "Charge it, then press G0" : "Press G0 to turn on", 8, 64);
  M5Cardputer.Display.drawString("(or the power switch)", 8, 80);
  if (!powerOffSave()) {   // never says saved when it wasn't
    M5Cardputer.Display.setTextColor(C_ALERT, C_BG);
    M5Cardputer.Display.drawString("Messages not saved", 8, 104);
  }
  delay(2500);
  powerOff();
}

// Held right now, for confirm.h: nothing, F alone, or anything else (G0 included). Exactly one key down that reads
// 'f' (or 'F' with caps lock) is F alone; with Shift, Fn or any second key it is something else.
static Keys alertKeys() {
  auto& kb = M5Cardputer.Keyboard;
  if (M5Cardputer.BtnA.isPressed()) return KEYS_OTHER;
  if (!kb.isPressed()) return KEYS_NONE;
  return kb.isPressed() == 1 && (kb.isKeyPressed('f') || kb.isKeyPressed('F')) ? KEYS_F : KEYS_OTHER;
}

bool uiStorageAlert(const char* title, const char* line1, const char* line2, const char* line3, bool ask) {
  M5Cardputer.Display.setRotation(1);   // can come before uiSplash()
  Confirm c;
  uint32_t start = millis();
  confirmStart(c, start);
  for (int drawn = -1;; delay(10)) {
    bool armed = confirmArmed(c);
    if (armed != drawn) {
      drawn = armed;
      M5Cardputer.Display.fillScreen(C_BG);
      M5Cardputer.Display.setFont(&fonts::AsciiFont8x16);
      M5Cardputer.Display.setTextColor(C_ALERT, C_BG);
      M5Cardputer.Display.drawString(title, 8, 8);
      M5Cardputer.Display.setTextColor(C_FG, C_BG);
      M5Cardputer.Display.drawString(line1, 8, 32);
      M5Cardputer.Display.setTextColor(C_DIM, C_BG);
      M5Cardputer.Display.drawString(line2, 8, 56);
      M5Cardputer.Display.drawString(line3, 8, 72);
      M5Cardputer.Display.setTextColor(armed ? C_ALERT : C_FG, C_BG);
      const char* hint = !ask ? "Any key: power off" : armed ? "Press F again to go ahead" : "F twice: go ahead";
      M5Cardputer.Display.drawString(hint, 8, 96);
      if (ask) M5Cardputer.Display.drawString("Any other key: power off", 8, 112);
    }
    M5Cardputer.update();
    Keys keys = alertKeys();
    if (!ask && keys == KEYS_F) keys = KEYS_OTHER;   // any key
    Answer a = confirmStep(c, keys, millis());
    if (a != ANSWER_WAIT) return a == ANSWER_YES;
    if (millis() - start > 300000) return false;   // unattended for 5 min: power off, keeping the data
  }
}

// ---------------------------------------------------------------- main loop

void uiSplash(bool formatting) {
  M5Cardputer.Display.setRotation(1);
  M5Cardputer.Display.fillScreen(C_BG);
  M5Cardputer.Display.setFont(&fonts::AsciiFont8x16);
  M5Cardputer.Display.setTextColor(C_FG, C_BG);
  M5Cardputer.Display.drawString("MeshCore Cardputer v" FW_VERSION, 8, 48);
  M5Cardputer.Display.setTextColor(C_DIM, C_BG);
  M5Cardputer.Display.drawString(formatting ? "Formatting the data" : "Starting...", 8, 72);
  if (formatting) M5Cardputer.Display.drawString("partition: up to a minute", 8, 88);
}

void uiBegin() {
  M5Cardputer.Display.setRotation(1);
  canvas.setColorDepth(16);
  canvas.createSprite(SCR_W, 135);
  canvas.setFont(&fonts::AsciiFont8x16);
  batt_pct = board.battPercent();
  seen_added = msg_added;
  go(prefs.onboarded ? S_INBOX : S_REGION);
  char held[COLS + 1];
  snprintf(held, sizeof(held), "Not saving: %s", storeNotSaving());
  if (!radio_ok) toast("RADIO FAIL: check LoRa Cap");
  else if (storeNotSaving()[0]) toast(held);   // the "!" on the status bar stays
  wake();
}

bool uiLoop() {
  M5Cardputer.update();
  uint32_t t = millis();

  Key k;
  if (readKey(k)) {
    bool was_off = disp == DISP_OFF;
    wake();
    if (!was_off) {   // the key that wakes the screen is not acted on
      screenKey(k);
      dirty = true;
    }
  }

  // G0: a short press sends a flood advert; held 3 s it powers off (a hint after 1 s)
  static uint32_t g0_down = 0;
  static bool g0_hint = false;
  if (M5Cardputer.BtnA.wasPressed()) { g0_down = t ? t : 1; g0_hint = false; wake(); }
  if (g0_down && M5Cardputer.BtnA.isPressed()) {
    if (t - g0_down >= 3000) { g0_down = 0; powerOffScreen(false); }
    else if (t - g0_down >= 1000 && !g0_hint) { g0_hint = true; toast("Keep holding to power off"); }
  }
  if (g0_down && M5Cardputer.BtnA.wasReleased()) {
    if (!g0_hint && prefs.onboarded) toast(client.sendAdvert(true) ? "Advert sent (flood)" : "Advert failed");
    else if (g0_hint) toast("Power off cancelled");
    g0_down = 0;
  }

  if (msg_added != seen_added) {
    // the newest received message among those added since the last look: one sent from the phone app can follow it
    // in the same loop (the engine handles radio, then the app)
    uint32_t added = msg_added - seen_added;
    seen_added = msg_added;
    Msg* m = NULL;
    for (int i = msgCount() - 1; i >= 0 && (uint32_t)(msgCount() - i) <= added && !m; i--) {
      if (!msgAt(i)->out) m = msgAt(i);
    }
    if (m) {
      if (prefs.beep) M5Cardputer.Speaker.tone(2800, 60);
      if (!screenShowsConv(m->conv)) {
        char name[32];
        ContactInfo* c = m->conv[0] == CONV_DM ? client.contactByConv(m->conv) : NULL;
        if (c) snprintf(name, sizeof(name), "%s: ", c->name); else name[0] = 0;
        char t2[COLS * 2];
        snprintf(t2, sizeof(t2), "%s%s", name, m->text);
        toast(t2);
      }
      wake();
    }
  }
  if (msg_seq != seen_seq) {
    seen_seq = msg_seq;
    dirty = true;
  }
  if (disp != DISP_OFF && screenTick()) dirty = true;   // live screens (test tab)

  if (t - last_tick > 500) {   // clock, signal, cursor blink
    last_tick = t;
    dirty = true;
    if (t - last_batt_read > 10000 || last_batt_read == 0) {
      last_batt_read = t;
      batteryCheck();
    }
  }

  if (dirty && disp != DISP_OFF) {
    canvas.fillSprite(C_BG);
    screenDraw();
    canvas.pushSprite(0, 0);
    dirty = false;
  }

  powerTick();
  return disp == DISP_OFF;
}
