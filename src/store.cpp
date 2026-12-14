#include <SPIFFS.h>
#include "file_swap.h"
#include "lazy_save.h"
#include "store.h"

Prefs prefs;
uint32_t msg_seq = 0;
uint32_t msg_added = 0;

static Msg msgs[MSG_LOG_SIZE];   // oldest first
static int msg_count = 0;
static LazySave msgs_save;      // when the log is saved (lazy_save.h)
static bool msgs_in_tmp = false;   // the log on flash is only in /msgs.tmp, its rename failing (loadFrom)

static bool readFile(const char* path, void* dest, size_t len) {
  File f = SPIFFS.open(path, "r");
  if (!f) return false;
  bool ok = f.read((uint8_t*)dest, len) == len;
  f.close();
  return ok;
}

// A reset, power loss or full flash during a save must never lose the previous file: write "<path>.tmp", check
// that all of it is there, then swap it in (file_swap.h). These are the SPIFFS calls it makes.
static bool spiffsWrite(const char* path, const void* src, size_t len) {
  File f = SPIFFS.open(path, "w", true);
  if (!f) return false;
  bool ok = f.write((const uint8_t*)src, len) == len;
  f.close();
  return ok;
}

static long spiffsSize(const char* path) {
  File f = SPIFFS.open(path, "r");
  long size = f && !f.isDirectory() ? (long)f.size() : -1;   // on SPIFFS a missing path opens as a directory
  f.close();
  return size;
}

static bool spiffsRemove(const char* path) { return SPIFFS.remove(path); }
static bool spiffsRename(const char* from, const char* to) { return SPIFFS.rename(from, to); }
static const FileOps SPIFFS_FILES = { spiffsWrite, spiffsSize, spiffsRemove, spiffsRename };

static bool writeFile(const char* path, const void* src, size_t len) { return swapSave(SPIFFS_FILES, path, src, len); }

// At boot: the file to read and its size (file_swap.h swapLoad). That is path, or its temp file while it is the only
// copy because its rename keeps failing: read from there, never written over; saves of path fail until a rename works.
static long loadFrom(const char* path, char* name, size_t size) {
  long n = swapLoad(SPIFFS_FILES, path, name, size);
  if (strcmp(name, path) != 0) Serial.printf("%s: only in %s (rename failed): read there, saves wait\n", path, name);
  return n;
}

// ---- prefs ----

void prefsDefaults() {
  memset(&prefs, 0, sizeof(prefs));
  prefs.version = PREFS_VERSION;
  prefs.region = REGION_CUSTOM;
  prefs.path_hash_size = 1;
  prefs.freq = LORA_FREQ;
  prefs.bw = LORA_BW;
  prefs.sf = LORA_SF;
  prefs.cr = LORA_CR;
  prefs.tx_power = LORA_TX_POWER;
  prefs.brightness = 2;
  prefs.screen_off = 1;
  prefs.beep = 1;
  prefs.auto_add = (1 << ADV_TYPE_CHAT) | (1 << ADV_TYPE_REPEATER);
  prefs.overwrite = 1;
}

void prefsLoad() {
  prefsDefaults();
  char from[32];
  loadFrom("/prefs", from, sizeof(from));
  File f = SPIFFS.open(from, "r");
  if (!f) return;
  f.read((uint8_t*)&prefs, sizeof(prefs));   // a shorter (older) file leaves the newer fields at their defaults
  f.close();
  if (prefs.version != PREFS_VERSION) prefsDefaults();
}

void prefsSave() {
  if (!writeFile("/prefs", &prefs, sizeof(prefs))) Serial.println("prefs save failed");
}

// ---- quick replies ----

char quick[QUICK_COUNT][QUICK_LEN];
static const char* QUICK_DEFAULTS[QUICK_COUNT] = {
  "OK", "Yes", "No", "Thanks!", "On my way", "Running late", "Where are you?", "All good here"
};

int quickCount() {
  int n = 0;
  while (n < QUICK_COUNT && quick[n][0]) n++;
  return n;
}

void quickLoad() {
  char from[32];
  loadFrom("/quick", from, sizeof(from));
  if (readFile(from, quick, sizeof(quick))) {
    for (int i = 0; i < QUICK_COUNT; i++) quick[i][QUICK_LEN - 1] = 0;
    return;
  }
  memset(quick, 0, sizeof(quick));
  for (int i = 0; i < QUICK_COUNT; i++) StrHelper::strncpy(quick[i], QUICK_DEFAULTS[i], QUICK_LEN);
}

void quickSave() {
  int n = 0;   // pack: drop the gaps left by removed replies
  for (int i = 0; i < QUICK_COUNT; i++) {
    if (!quick[i][0]) continue;
    if (i != n) memcpy(quick[n], quick[i], QUICK_LEN);
    n++;
  }
  for (int i = n; i < QUICK_COUNT; i++) memset(quick[i], 0, QUICK_LEN);
  if (!writeFile("/quick", quick, sizeof(quick))) Serial.println("quick save failed");
}

// ---- contacts ----

struct ContactRec {   // on-flash form of ContactInfo (minus the cached shared secret)
  uint8_t  pub_key[PUB_KEY_SIZE];
  char     name[32];
  uint8_t  type, flags, out_path_len;
  uint8_t  out_path[MAX_PATH_SIZE];
  uint32_t last_advert_timestamp, lastmod;
  int32_t  gps_lat, gps_lon;
};

bool contactsLoad(BaseChatMesh& mesh) {
  File f = SPIFFS.open("/contacts", "r");
  if (!f) return false;
  ContactRec r;
  while (f.read((uint8_t*)&r, sizeof(r)) == sizeof(r)) {
    ContactInfo c;
    memset(&c, 0, sizeof(c));
    c.id = mesh::Identity(r.pub_key);
    memcpy(c.name, r.name, sizeof(c.name));
    c.type = r.type;
    c.flags = r.flags;
    c.out_path_len = r.out_path_len;
    memcpy(c.out_path, r.out_path, sizeof(c.out_path));
    c.last_advert_timestamp = r.last_advert_timestamp;
    c.lastmod = r.lastmod;
    c.gps_lat = r.gps_lat;
    c.gps_lon = r.gps_lon;
    if (!mesh.addContact(c)) break;
  }
  f.close();
  return true;
}

// ---- channels ----

bool channelsLoad(BaseChatMesh& mesh) {
  ChannelDetails chs[MAX_GROUP_CHANNELS];
  if (!readFile("/channels", chs, sizeof(chs))) return false;
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) mesh.setChannel(i, chs[i]);
  return true;
}

// ---- message log ----

int msgCount() { return msg_count; }

Msg* msgAt(int i) { return &msgs[i]; }

static void msgRemove(int i) {
  memmove(&msgs[i], &msgs[i + 1], (msg_count - i - 1) * sizeof(Msg));
  msg_count--;
}

Msg* msgAdd() {
  if (msg_count == MSG_LOG_SIZE) {
    // evict the oldest message of the conversation with the most messages,
    // so a busy Public channel can't push out a quiet DM thread
    int victim = 0, most = 0;
    for (int i = 0; i < msg_count; i++) {
      int n = 0;
      for (int j = i; j < msg_count; j++) n += memcmp(msgs[j].conv, msgs[i].conv, CONV_ID_LEN) == 0;
      if (n > most) { most = n; victim = i; }
    }
    msgRemove(victim);
  }
  Msg* m = &msgs[msg_count++];
  memset(m, 0, sizeof(*m));
  msg_seq++;
  msg_added++;
  msgsChanged();
  return m;
}

void msgsChanged() { lazyChanged(msgs_save, millis()); }

void msgsDeleteConv(const uint8_t conv[]) {
  for (int i = msg_count - 1; i >= 0; i--) {
    if (memcmp(msgs[i].conv, conv, CONV_ID_LEN) == 0) msgRemove(i);
  }
  msg_seq++;
  msgsChanged();
}

void msgsLoad() {
  char from[32];
  long size = loadFrom("/msgs", from, sizeof(from));
  msgs_in_tmp = strcmp(from, "/msgs") != 0;
  if (msgs_in_tmp && !wholeRecords(size, sizeof(Msg), MSG_LOG_SIZE)) {   // torn, or not ours
    Serial.printf("msgs: %ld bytes, not a whole log: its whole records are read\n", size);   // as once renamed in
  }
  File f = SPIFFS.open(from, "r");
  if (!f) return;
  while (msg_count < MSG_LOG_SIZE && f.read((uint8_t*)&msgs[msg_count], sizeof(Msg)) == sizeof(Msg)) {
    Msg& m = msgs[msg_count++];
    if (m.status == ST_SENDING) m.status = ST_FAILED;   // retries don't survive a reboot
  }
  f.close();
}

static void msgsSave() {
  bool ok = writeFile("/msgs", msgs, msg_count * sizeof(Msg));
  if (ok) msgs_in_tmp = false;              // the save finished the swap first
  lazyAttempted(msgs_save, millis(), ok);   // unsaved until a save completes
  if (!ok) {
    Serial.printf("msgs save failed (%u of %u attempts), next try in %u s\n", (unsigned)msgs_save.failed,
                  (unsigned)msgs_save.attempts, (unsigned)(LAZY_RETRY_MS / 1000));
  }
}

// ---- housekeeping ----

void storeLoop() {
  if (lazyDue(msgs_save, millis())) msgsSave();
}

const LazySave& msgsSaveState() { return msgs_save; }
bool msgsOnlyInTmp() { return msgs_in_tmp; }

void storeFlush() {
  if (msgs_save.unsaved) msgsSave();   // at once, even while a failed save waits for its retry
}

void storeWipe() {
  SPIFFS.format();
  ESP.restart();
}
