#include <Arduino.h>
#include <SPIFFS.h>
#include <driver/rtc_io.h>
#include <esp_partition.h>
#include <dirent.h>
#include <M5Cardputer.h>
#include <helpers/ArduinoHelpers.h>
#include <helpers/MultiSerialInterface.h>
#include <helpers/esp32/SerialBLEInterface.h>
#include "target.h"
#include "chat_client.h"
#include "ui.h"
#include "reboot_save.h"
#include "wardrive.h"
#include "data_guard.h"
#include "identity_fence.h"
#include "data_partition.h"

// Same objects and setup order as MeshCore's companion_radio main.cpp: the official engine serves the phone app
// over Bluetooth, and the device UI (ChatClient + ui) is its listener. MeshCore's store reaches the data volume
// through a fence that keeps it from replacing an identity the boot check found (identity_fence.h).
static FencedVolume data_volume;
DataStore store(data_volume, rtc_clock);
StdRNG fast_rng;
SimpleMeshTables tables;
MyMesh the_mesh(radio_driver, fast_rng, rtc_clock, tables, store);
MultiSerialInterface interface_manager;
SerialBLEInterface bluetooth_interface;
// The engine's link to the phone app: before a reboot the app asks for, the message log is saved (reboot_save.h).
// Everything passes through untouched.
static RebootSaveLink<BaseSerialInterface> reboot_save(interface_manager, storeFlush);
// The engine talks to the app through this: it passes everything through and logs the app's text sends (sent_msgs.h)
static void appSent(const AppSend& s) { client.onAppSend(s); }
static AppSendTap<BaseSerialInterface> app_link(reboot_save, appSent);

bool radio_ok = false;
uint32_t loop_max_ms = 0;

// Before v0.3 our own files held the node settings, contacts and channels: copy them over once.
static void migrateOldData() {
  if (prefs.onboarded && !SPIFFS.exists("/prefs.json") && !SPIFFS.exists("/new_prefs")) {
    NodePrefs& np = client.node();
    StrHelper::strncpy(np.node_name, prefs.name, sizeof(np.node_name));
    np.freq = prefs.freq;
    np.bw = prefs.bw;
    np.sf = prefs.sf;
    np.cr = prefs.cr;
    np.tx_power_dbm = prefs.tx_power;
    np.path_hash_mode = prefs.path_hash_size - 1;
    uint8_t chat = 1 << ADV_TYPE_CHAT, rpt = 1 << ADV_TYPE_REPEATER;
    int mode = prefs.auto_add == 0 ? ADD_OFF : prefs.auto_add == chat ? ADD_CHAT :
               prefs.auto_add == (chat | rpt) ? ADD_CHAT_RPT : ADD_ALL;
    client.setAddMode(mode, prefs.overwrite);   // saves the node prefs
    client.applyRadio();
  }
  if (!SPIFFS.exists("/contacts3") && contactsLoad(the_mesh)) store.saveContacts(&the_mesh);
  if (!SPIFFS.exists("/channels2") && channelsLoad(the_mesh)) store.saveChannels(&the_mesh);
}

void bluetoothApply() {   // on only once onboarded (no app-driven TX before a region is chosen) and not turned off
  if (prefs.onboarded && !prefs.ble_off) interface_manager.enableBluetooth();
  else interface_manager.disableBluetooth();
}

// GPS (Settings > GPS: off / clock / location). The module has no power switch and draws ~30 mA while tracking,
// so it only runs in short sessions and sits in CASIC standby otherwise (wakes on its timer or on any command; each
// wake-up prints a banner, which starts the next session). A session streams GGA + RMC and ends as soon as it has
// what it came for:
//   clock:     two valid fixes a second apart agree -> set the clock; next session in 6 h
//   location:  3 agreeing fixes and HDOP <= 2 (or the best after 20 s) -> position; next session in 10 min
//   request:   the same position, once (send my location / refresh), in any mode
// No fix in time (indoors): give up and retry in 30 min. Ephemeris stays valid ~4 h, so a recent fix means a quick
// restart and a shorter timeout; otherwise allow a cold start. By a window a fix can still take 20-40 s.
// Typical cost in location mode: ~5-35 s at 30 mA every 10 min, ~0.3-2 mA on average.
#define GPS_CLOCK_SECS   21600    // clock only (and "off"): sleep 6 h; the RTC drifts ~0.1 s an hour
#define GPS_LOC_SECS     600      // location: a fresh position every 10 min
#define GPS_RETRY_SECS   1800     // no fix: retry in 30 min
#define GPS_HOT_MS       90000UL  // session timeout after a fix in the last 4 h
#define GPS_COLD_MS      150000UL // ... otherwise
#define GPS_REQ_MS       180000UL // ... when the user asked and is watching (can cancel)
#define GPS_GOOD_HDOP    2.0f
#define GPS_SETTLE_MS    20000UL  // take the best position after this long even if HDOP stays above 2
uint8_t gps_state = GPS_OFF;
GpsPos gps_pos;
uint32_t gps_pos_ms;     // millis() of gps_pos
bool gps_req;
static bool gps_track;   // wardrive logger: one long session, a position every second
static uint32_t gps_start, gps_first_valid, gps_last_t, gps_wake_at, gps_fix_ms, gps_clock_ms;
static uint8_t gps_stable;

static void gpsIdle(uint32_t secs) {   // end a session: standby until the next one
  gps_req = false;
  gps_state = prefs.gps ? GPS_FIX : GPS_OFF;
  if (!prefs.gps) secs = GPS_CLOCK_SECS;   // off: re-sent each time it wakes by itself
  gpsOutput(false);
  gpsStandby(secs);
  gps_wake_at = millis() + secs * 1000UL + 60000;
}

static void gpsStart() {   // also wakes it from standby; the banner that follows re-sends the output setting
  gps_state = GPS_SEARCH;
  gps_start = millis();
  gps_first_valid = gps_last_t = 0;
  gps_stable = 0;
  gpsOutput(true);
}

void gpsApply() {
  if (gps_track) return;   // the logger keeps it on; its mode applies when the logger stops
  if (prefs.gps) gpsStart();
  else if (!gps_req) gpsIdle(GPS_CLOCK_SECS);
}

void gpsRequest() {
  if (gps_pos.at && client.now() - gps_pos.at < 60) return;   // fresh enough
  gps_req = true;
  if (gps_state != GPS_SEARCH) gpsStart();
}

void gpsTrack(bool on) {
  gps_track = on;
  if (on) { if (gps_state != GPS_SEARCH) gpsStart(); }
  else gpsApply();   // back to the mode's sessions (or standby)
}

uint32_t gpsSearchSecs() { return gps_state == GPS_SEARCH ? (millis() - gps_start) / 1000 : 0; }

bool myPosition(double& lat, double& lon) {
  if (gps_pos.at) { lat = gps_pos.lat; lon = gps_pos.lon; return true; }
  lat = sensors.node_lat;   // set from the phone app (or a fix saved before a reboot)
  lon = sensors.node_lon;
  return lat != 0 || lon != 0;
}

// Phone app: GPS on/off. Off -> off; on keeps clock or location, and from off picks location (what "GPS on" means on
// other MeshCore boards: the node keeps a position).
const char* CardputerSensors::getSettingValue(int i) const { return i == 0 ? (prefs.gps ? "1" : "0") : NULL; }

bool CardputerSensors::setSettingValue(const char* name, const char* value) {
  if (strcmp(name, "gps") != 0) return false;   // e.g. "gps_interval": ours is fixed (10 min)
  uint8_t mode = strcmp(value, "0") == 0 ? GPS_MODE_OFF : prefs.gps ? prefs.gps : GPS_MODE_LOC;
  if (mode != prefs.gps) {
    prefs.gps = mode;
    prefsSave();
    gpsApply();
  }
  return true;
}

// MeshCore's CLI (the phone app's command line, a contact allowed remote CLI) asks the board before its own commands:
// save the message log before its "reboot" (reboot_save.h). Nothing is handled here.
bool CardputerBoard::handleCommand(const char* command, uint32_t, char*) {
  if (rebootCommand(command)) storeFlush();
  return false;
}

static void gpsSetPosition(const GpsFix& f) {
  gps_pos.lat = f.lat;
  gps_pos.lon = f.lon;
  gps_pos.acc_m = (uint16_t)constrain(f.hdop * 5.0f, 2.0f, 999.0f);   // rough: HDOP x ~5 m receiver error
  gps_pos.at = f.time;
  gps_pos_ms = millis();
  if (Serial) Serial.printf("GPS position, hdop %.1f, %d sats\n", f.hdop, f.sats);
  if (prefs.gps != GPS_MODE_LOC) return;   // requests in other modes don't move the node's location
  // the node's location (adverts if shared, the phone app); saved only after a real move, to spare the flash
  NodePrefs& np = client.node();
  bool moved = fabs(np.node_lat - f.lat) > 0.0005 || fabs(np.node_lon - f.lon) > 0.0005;   // ~50 m
  sensors.node_lat = f.lat;
  sensors.node_lon = f.lon;
  if (moved) client.saveNode();
}

static void gpsLoop() {
  GpsFix f;
  bool woke;
  bool got = gpsRead(f, woke);   // also drains anything the module sent
  uint32_t ms = millis();
  if (woke) {
    if (Serial) Serial.println("GPS awake");
    if (gps_state == GPS_SEARCH) gpsOutput(true);   // woken by our command: it may have missed it
    else if (prefs.gps || gps_req) gpsStart();       // its standby ran out: next session
    else gpsIdle(GPS_CLOCK_SECS);                    // off: back to sleep
    return;
  }
  if (gps_state != GPS_SEARCH) {
    if (gps_state == GPS_FIX && (int32_t)(ms - gps_wake_at) > 0) gpsStart();   // never heard it wake: try anyway
    return;
  }
  bool want_pos = prefs.gps == GPS_MODE_LOC || gps_req;
  if (got && f.time >= CLOCK_SANE_MIN) {
    gps_stable = gps_last_t && f.time - gps_last_t >= 1 && f.time - gps_last_t <= 2 ? gps_stable + 1 : 1;
    gps_last_t = f.time;
    if (!gps_first_valid) gps_first_valid = ms;
    gps_fix_ms = ms;   // ephemeris is fresh: the next start is a hot one
    // GPS time beats the app and the mesh; once per clock interval is plenty
    if (gps_stable >= 2 && (!gps_clock_ms || ms - gps_clock_ms > (GPS_CLOCK_SECS - 600) * 1000UL)) {
      client.setClock(f.time, CLOCK_GPS);
      gps_clock_ms = ms;
      if (Serial) Serial.printf("GPS clock set: %u\n", (unsigned)f.time);
    }
    if (gps_track) {   // every fix once two agree; not the node's location (that would save every 50 m)
      if (gps_stable >= 2) {
        gps_pos.lat = f.lat;
        gps_pos.lon = f.lon;
        gps_pos.acc_m = (uint16_t)constrain(f.hdop * 5.0f, 2.0f, 999.0f);
        gps_pos.at = f.time;
        gps_pos_ms = ms;
        gps_req = false;
      }
    } else if (!want_pos && gps_stable >= 2) {
      gpsIdle(GPS_CLOCK_SECS);
    } else if (want_pos && gps_stable >= 3 && (f.hdop <= GPS_GOOD_HDOP || ms - gps_first_valid > GPS_SETTLE_MS)) {
      gpsSetPosition(f);
      gpsIdle(prefs.gps == GPS_MODE_LOC ? GPS_LOC_SECS : GPS_CLOCK_SECS);
    }
    return;
  }
  if (gps_track) return;   // no timeout while logging: it keeps looking
  bool hot = gps_fix_ms && ms - gps_fix_ms < 4 * 3600000UL;
  if (ms - gps_start > (gps_req ? GPS_REQ_MS : hot ? GPS_HOT_MS : GPS_COLD_MS)) {
    if (Serial) Serial.println("GPS: no fix, retry later");
    gpsIdle(GPS_RETRY_SECS);
  }
}

// ---- power off (G0 held 3 s, an empty battery, or MeshCore's CLI "poweroff" / "shutdown") ----
// Deep sleep with everything else off; G0 turns it back on (a normal boot; the clock survives). The GPS can't be
// switched off, only put in standby for up to 6 h, so a timer wakes the ESP32 just after it, sends it back to sleep
// and goes straight back to deep sleep.
RTC_DATA_ATTR static uint8_t soft_off;   // survives deep sleep: "off", as opposed to a normal reset

static void gpsSleepLong() {
  gpsOutput(false);                       // wakes it if it's in standby: commands right after waking get lost
  uint32_t t = millis();
  while (millis() - t < 1200) { while (Serial1.available()) Serial1.read(); delay(10); }
  gpsStandby(GPS_CLOCK_SECS);
  Serial1.flush();
}

static void deepSleep() {
  soft_off = 1;
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);                          // G0 pressed
  esp_sleep_enable_timer_wakeup((GPS_CLOCK_SECS + 60) * 1000000ULL);   // just after the GPS wakes itself
  esp_deep_sleep_start();
}

// MeshCore's CLI (the phone app's command line, a contact allowed remote CLI) powers off through the board. Its
// ESP32Board::powerOff() went straight to deep sleep: no save, the GPS not put in standby, no G0 wake-up. This is the
// device's own power off instead, with its screen and the save first. It doesn't return, as the engine expects.
void CardputerBoard::powerOff() { powerOffScreen(false); }

// First, while the screen says "Powering off": stop the logger and save the message log, once (powerOff() asks again,
// for the stops at boot that power off without the screen: before the log is loaded nothing is unsaved, so they
// write nothing). False when changes are still unsaved (the save failed, or was refused because the boot kept the
// log's file as it found it: store.h msgsFileFlags()); they are lost when the power goes, and the screen says so.
// The power off goes on: the user asked for it, or the battery is empty, and what makes a save fail here (a full
// flash, a rename that keeps failing) mostly lasts, so stopping would only put off the same loss.
static bool off_save_done = false, off_saved = false;
bool powerOffSave() {
  if (off_save_done) return off_saved;
  off_save_done = true;
  wdStop();
  storeFlush();
  off_saved = !msgsSaveState().unsaved;   // only a completed save clears it (lazy_save.h)
  const char* held = storeNotSaving();     // the settings and quick replies too: their last save failed, or held
  if (Serial) {
    Serial.printf("power off: %s%s%s\n", off_saved ? "no unsaved msgs" : "msgs NOT saved",
                  held[0] ? "; not saving: " : "", held);
  }
  return off_saved;
}

void powerOff() {
  powerOffSave();
  if (radio_ok) radio.sleep(false);       // cold sleep, TCXO off
  digitalWrite(P_LORA_NSS, HIGH);         // keep the radio deselected while the ESP32 sleeps
  rtc_gpio_hold_en((gpio_num_t)P_LORA_NSS);
  // a storage alert can stop the boot before gpsBegin(): without its serial port the standby command would go
  // nowhere and the GPS would keep tracking (~30 mA) until the timer wake
  if (!Serial1) Serial1.begin(115200, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);
  gpsSleepLong();
  M5Cardputer.Speaker.end();
  M5Cardputer.Display.setBrightness(0);
  M5Cardputer.Display.sleep();
  while (digitalRead(GPIO_NUM_0) == LOW) delay(10);   // still holding G0: it would wake at once
  delay(50);
  if (Serial) { Serial.println("power off"); Serial.flush(); }
  deepSleep();
}

// ---- which partition holds the node's data (data_partition.h) ----

#ifndef DATA_PARTITION
  #define DATA_PARTITION "meshcore"   // build flag: -D DATA_PARTITION='"name"'
#endif
#ifndef DATA_PARTITION_STRICT
  #define DATA_PARTITION_STRICT 0     // 1: use only the partition labelled DATA_PARTITION, never a lone SPIFFS one
#endif
static_assert(sizeof(DATA_PARTITION) <= 17, "partition labels are at most 16 characters");
#define MAX_DATA_PARTS 32

// The chosen partition. SPIFFS.begin(), the format after a failed mount and SPIFFS.format() (factory reset, also
// the phone app's) all reach it through its label.
static const esp_partition_t* data_part;

static DataChoice findDataPartition() {
  DataPartition parts[MAX_DATA_PARTS];
  const esp_partition_t* found[MAX_DATA_PARTS];
  int n = 0;
  bool all = true;
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, NULL);
  for (; it; it = esp_partition_next(it)) {   // table order
    if (n == MAX_DATA_PARTS) { all = false; break; }
    found[n] = esp_partition_get(it);
    parts[n] = { found[n]->label, (uint8_t)found[n]->subtype };
    n++;
  }
  esp_partition_iterator_release(it);
  if (!all) return { PICK_AMBIGUOUS, -1 };   // can't see the whole table: don't guess
  DataChoice c = choosePartition(parts, n, DATA_PARTITION, DATA_PARTITION_STRICT);
  if (c.index < 0) return c;
  // the lookup esp_spiffs_init() does with a label (first data partition with it, any subtype) must lead back here
  if (esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, found[c.index]->label) !=
      found[c.index])
    return { PICK_AMBIGUOUS, -1 };
  data_part = found[c.index];
  return c;
}

static void dataPartitionStop(PickResult why) {   // nothing was mounted or changed
  switch (why) {
    case PICK_MISSING:
      uiStorageAlert("No data partition", "The partition table has no", "SPIFFS data partition.",
                     "Nothing was changed.", false);
      break;
    case PICK_AMBIGUOUS:
      uiStorageAlert("Which data partition?", "None is clearly MeshCore's.", "Label MeshCore's",
                     "\"" DATA_PARTITION "\". Nothing changed.", false);
      break;
    case PICK_NAMED_MISSING:
      uiStorageAlert("No \"" DATA_PARTITION "\" partition", "This build uses only the data",
                     "partition with that label.", "Nothing was changed.", false);
      break;
    default:   // PICK_NAMED_NOT_SPIFFS, PICK_NAMED_TWICE
      uiStorageAlert("Bad \"" DATA_PARTITION "\" partition", "It must exist once, with", "subtype spiffs.",
                     "Nothing was changed.", false);
      break;
  }
  powerOff();
}

// ---- data partition and identity: never wiped without the owner ----

static bool readData(uint32_t offset, uint8_t* dest, size_t len) {
  return esp_partition_read(data_part, offset, dest, len) == ESP_OK;
}

static const char* probeText(DataProbe p) {
  switch (p) {
    case PROBE_LITTLEFS:   return "Holds another app's LittleFS";
    case PROBE_READ_ERROR: return "Flash read error";
    default:               return "Damaged or unknown data";
  }
}

// The chosen data partition didn't mount. Format it at once only if it is verifiably empty (first boot); otherwise
// only if the owner agrees. Declining keeps every byte and powers off. True once mounted. The probe reads data_part
// itself and the format reaches it by its label, which findDataPartition() checked leads back to it.
static bool recoverData() {
  bool found = data_part != NULL;
  if (!found) {
    uiStorageAlert("No data partition", "The partition table has no", "SPIFFS data partition.",
                   "Nothing was changed.", false);
    return false;
  }
  DataProbe probe = probeData(readData, data_part->size);
  bool agreed = formatNeedsOwner(found, probe) &&
                uiStorageAlert("Data partition unreadable", probeText(probe), "Formatting erases it and",
                               "creates a NEW identity.", true);
  if (!shouldFormat(found, probe, agreed)) return false;
  uiSplash(true);
  return SPIFFS.begin(true, "/spiffs", 10, data_part->label);   // formats the data partition (the chosen one only)
}

// Read-only: the volume's file list, then the identity file read the way MeshCore reads it. seen gets its bytes.
static IdentityStep identityCheck(uint8_t seen[IDENTITY_FILE_SIZE]) {
  IdentityFacts f = { false, 0, false, false, -1, -1 };
  DIR* dir = opendir("/spiffs");   // POSIX, not File::openNextFile(): that stops at a file that won't open
  if (dir) {
    struct dirent* e;
    for (errno = 0; (e = readdir(dir)); errno = 0) {   // NULL with errno set = a read error, not the end
      const char* name = e->d_name[0] == '/' ? e->d_name + 1 : e->d_name;
      f.files++;
      if (strcmp(name, IDENTITY_FILE + 1) == 0) f.id_listed = true;
    }
    f.listed = errno == 0;
    closedir(dir);
  }
  File file = SPIFFS.open(IDENTITY_FILE, "r");
  if (file && !file.isDirectory()) {   // on SPIFFS a missing path opens as a directory
    f.id_opened = true;
    f.id_size = file.size();
    f.id_read = file.read(seen, IDENTITY_FILE_SIZE);
  }
  file.close();
  return identityStep(f);
}

// MeshCore makes and saves a new identity without asking whenever it can't load one. Decide first, from read-only
// checks, before anything else writes to the volume (prefs recovery, migrations). Powers off, keeping everything,
// unless it is safe to go on; returns what was found, and seen what was read.
static IdentityStep identityGuard(uint8_t seen[IDENTITY_FILE_SIZE]) {
  IdentityStep step = identityCheck(seen);
  bool go = true;
  switch (step) {
    case ID_TRUNCATED:
      go = uiStorageAlert("Identity file damaged", "It is shorter than a key.", "Going ahead creates a NEW",
                          "identity for this node.", true);
      break;
    case ID_MISSING:
      go = uiStorageAlert("Identity file missing", "No identity, but node data", "Going ahead creates a NEW",
                          "identity for this node.", true);
      break;
    case ID_UNREADABLE:   // e.g. a flash read error: powering off keeps it, to retry or to back it up and recover
      go = uiStorageAlert("Identity file unreadable", "Kept as is: power off, then", "retry or back it up. Going",
                          "ahead creates a NEW one.", true);
      break;
    case ID_UNKNOWN:
      uiStorageAlert("Data volume unreadable", "Its file list can't be read.", "Back it up with a computer.",
                     "Nothing was changed.", false);
      go = false;
      break;
    default:   // ID_LOAD, ID_CREATE
      break;
  }
  if (!go) powerOff();   // identity file and node data kept untouched
  return step;
}

static void wipe(void* p, size_t n) {   // volatile, so the compiler can't drop it as a dead store
  volatile uint8_t* b = (volatile uint8_t*)p;
  while (n--) *b++ = 0;
}

// Right after MyMesh::begin(), before the radio or Bluetooth use the identity: the file must hold exactly the identity
// MeshCore runs with, and for a loaded one, what the check read. Otherwise MeshCore's own read failed after ours (its
// save of a new identity was refused, so the file is as it was), or a new identity didn't save: stop. Nothing has
// been sent by then. Read-only.
static void identitySettle(IdentityStep step, uint8_t seen[IDENTITY_FILE_SIZE]) {
  uint8_t now[IDENTITY_FILE_SIZE], prv_pub[IDENTITY_FILE_SIZE], running[IDENTITY_FILE_SIZE];
  IdentityStep now_step = identityCheck(now);
  the_mesh.self_id.writeTo(prv_pub, sizeof(prv_pub));   // private key (64), then public key (32)
  memcpy(running, prv_pub + 64, IDENTITY_PUB_SIZE);     // to file order: public key, then private key
  memcpy(running + IDENTITY_PUB_SIZE, prv_pub, 64);
  bool ok = identitySettled(step, seen, now_step, now, running);
  wipe(now, sizeof(now));   // private keys: no copies left on the stack
  wipe(prv_pub, sizeof(prv_pub));
  wipe(running, sizeof(running));
  wipe(seen, IDENTITY_FILE_SIZE);
  if (ok) return;
  if (step == ID_LOAD)
    uiStorageAlert("Identity read failed", "MeshCore didn't load it.", "It was kept as is and", "nothing was sent.",
                   false);
  else
    uiStorageAlert("Identity not saved", "The new one didn't read", "back. Nothing was sent;", "turn on to retry.",
                   false);
  powerOff();
}

void setup() {
  if (esp_reset_reason() == ESP_RST_DEEPSLEEP && soft_off) {
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {   // still off: put the GPS back to sleep
      Serial1.begin(115200, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);
      gpsSleepLong();
      deepSleep();
    }
    soft_off = 0;   // G0: turn on
  }
  rtc_gpio_hold_dis((gpio_num_t)P_LORA_NSS);
  Serial.begin(115200);
  board.begin();
  // the splash uses the saved colour scheme; only a format (~22 s) shows one before prefs exist
  DataChoice data = findDataPartition();
  bool fs_ok = data.index >= 0 && SPIFFS.begin(false, "/spiffs", 10, data_part->label);
  uint8_t id_seen[IDENTITY_FILE_SIZE] = {};   // the identity as read before MeshCore loads it
  IdentityStep id_step = ID_CREATE;
  if (fs_ok) id_step = identityGuard(id_seen);   // before prefsLoad(): it may finish an interrupted save
  if (fs_ok) prefsLoad();
  themeApply();
  uiSplash(false);
  if (data.index < 0) dataPartitionStop(data.result);
  if (!fs_ok) {
    if (!recoverData()) powerOff();   // data kept untouched
    id_step = identityGuard(id_seen);
    prefsLoad();
  }

  radio_ok = radio_init();
  fast_rng.begin(radio_ok ? radio_driver.getRngSeed() : esp_random());

  gpsBegin();
  gpsApply();
  int mv = board.getBattMilliVolts();   // turned on with an empty battery (under 2.5 V = no battery reading)
  if (mv > 2500 && mv < BATT_EMPTY_MV + 50) powerOffScreen(true);
  data_volume.attach(data_part->label);   // the chosen partition, mounted above by its label
  data_volume.identityWritable(identityWritable(id_step));
  store.begin();
  the_mesh.begin();
  data_volume.identityWritable(false);   // and from here on, for good
  identitySettle(id_step, id_seen);
  migrateOldData();
  msgsLoad();
  quickLoad();

  // as MeshCore does on boards with a screen: a random PIN each boot (shown in settings), unless the app set one
  if (client.node().ble_pin == 0) the_mesh.setBLEPin(fast_rng.nextInt(100000, 999999));
  else the_mesh.setBLEPin(client.node().ble_pin);
  bluetooth_interface.begin(BLE_NAME_PREFIX, client.node().node_name, the_mesh.getBLEPin());
  interface_manager.addInterface(InterfaceType::Bluetooth, &bluetooth_interface);
  the_mesh.startInterface(app_link);
  bluetoothApply();
  the_mesh.setListener(&client);

  uiBegin();
  Serial.printf("MeshCore Cardputer v%s, boot ok, free heap %u\n", FW_VERSION, ESP.getFreeHeap());
}

void loop() {
  uint32_t loop_start = millis();
  // Nothing is received or transmitted until onboarding has picked a legal region.
  if (radio_ok && prefs.onboarded) {
    the_mesh.loop();
    interface_manager.loop();
    client.loop();
  }

  static uint32_t next_log = 0;
  if ((int32_t)(millis() - next_log) >= 0) {   // health line for `pio device monitor`
    next_log = millis() + 10000;
    if (radio_ok) client.logStatus();
  }
  rtc_clock.tick();

  gpsLoop();
  if (radio_ok && prefs.onboarded) wdLoop();

  storeLoop();
  bool display_off = uiLoop();
  loop_max_ms = max(loop_max_ms, (uint32_t)(millis() - loop_start));
  delay(display_off ? 20 : 5);
}
