#pragma once
// Persistent state of the device UI: its prefs and the message log. Contacts, channels and node settings belong to
// MeshCore's companion engine (DataStore: /contacts3, /channels2, /prefs.json). Flash FS = SPIFFS.

#include <Arduino.h>
#include <helpers/BaseChatMesh.h>
#include "lazy_save.h"

#define PREFS_VERSION   1
#define REGION_CUSTOM   0xFF

struct Prefs {
  uint8_t version;
  uint8_t onboarded;        // 0 = never transmit, show onboarding
  uint8_t region;           // index into PRESETS, or REGION_CUSTOM (label only; values are in NodePrefs)
  // name and radio settings live in NodePrefs (shared with the app) since v0.3; these are only read to migrate
  uint8_t path_hash_size;   // 1..3
  char    name[32];
  float   freq, bw;
  uint8_t sf, cr;
  int8_t  tx_power;
  uint8_t brightness;       // index into BRIGHTNESS_LEVELS
  uint8_t screen_off;       // index into SCREEN_OFF_SECS
  uint8_t beep;
  int8_t  tz_hours;
  uint8_t reserved;         // v1 files end here (this byte was struct padding, so it may hold 0)
  // fields below were added after v1: older (shorter) files simply keep the defaults
  uint8_t auto_add;         // (migration only) bit (1 << ADV_TYPE_*) = auto-add that node type
  uint8_t overwrite;        // (migration only) contacts full: replace the oldest non-favourite
  uint8_t ble_off;          // 1 = Bluetooth (phone app link) disabled
  uint8_t theme;            // index into THEMES (colour scheme), 0 = amber
  uint8_t test_tab;         // 1 = show the 6 TST tab (packets, stats, RSSI)
  uint8_t gps;              // 1 = set the clock from the GPS
};

extern Prefs prefs;
void prefsDefaults();
void prefsLoad();
void prefsSave();

// ---- quick replies (/quick: QUICK_COUNT x QUICK_LEN raw chars, frozen layout; absent = defaults) ----

#define QUICK_COUNT 8
#define QUICK_LEN   48        // incl. the terminating 0
extern char quick[QUICK_COUNT][QUICK_LEN];   // used ones packed at the front, the rest empty
int  quickCount();
void quickLoad();
void quickSave();             // packs, then saves

// pre-v0.3 contact / channel files, read once to migrate into the companion engine; false if absent
bool contactsLoad(BaseChatMesh& mesh);
bool channelsLoad(BaseChatMesh& mesh);

// ---- message log (msg_log.h) ----

#include "msg_log.h"
static_assert(MSG_TEXT_LEN == MAX_TEXT_LEN, "a log record holds the longest text MeshCore sends");

void storeLoop();           // performs lazy saves
void storeFlush();          // saves anything pending now, once (power off); msgsSaveState().unsaved after: it didn't
// Which files aren't being saved, for the screen: "" or e.g. "msgs+prefs" ("replies": quick replies). Held since the
// boot (file_swap.h: the flash holds, or may hold, more than was read, and is never written over before a reboot), or
// the last save failed (the log retries; prefs and replies save again at their next change).
const char* storeNotSaving();
const LazySave& msgsSaveState();   // the log's save counts (the serial health line)
const char* msgsFileFlags();   // what the boot found that no save has cleared yet, for the health line: "" when the
                               // log came whole from /msgs (file_swap.h swapFlags)
void storeWipe();           // factory reset
