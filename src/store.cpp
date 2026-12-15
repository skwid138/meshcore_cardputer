#include <SPIFFS.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "file_swap.h"
#include "lazy_save.h"
#include "store.h"
#include "msg_record.h"

Prefs prefs;
uint32_t msg_seq = 0;
uint32_t msg_added = 0;

static Msg msgs[MSG_LOG_SIZE];   // oldest first
static int msg_count = 0;
static LazySave msgs_save;      // when the log is saved (lazy_save.h)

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

// A missing file and a failed query must not look alike (file_swap.h): Arduino's File can't tell them apart (when
// stat() fails, for any reason, SPIFFS.open(path, "r") opens a directory), so this asks stat() itself. ESP-IDF's
// SPIFFS sets ENOENT only when its lookup finds no such name; a flash read error is EIO.
static long spiffsSize(const char* path) {
  char full[40];
  snprintf(full, sizeof(full), "/spiffs%s", path);   // SPIFFS.begin()'s base path (main.cpp)
  struct stat st;
  if (stat(full, &st) == 0) return (long)st.st_size;
  return errno == ENOENT ? FILE_ABSENT : FILE_UNKNOWN;
}

// Why a read stopped short matters too (file_swap.h): ESP-IDF's SPIFFS sets ENOENT for a name it can't find and for a
// data page marked deleted (SPIFFS_ERR_DELETED, checked as pages are read: data gone, or moved by the garbage
// collection with the file's index not yet rewritten); any other failure, including pages reused since, is EIO.
// Arduino's File hides errno, so this reads through the VFS. A read that fails part-way returns nothing of that call,
// so it reads one data page's worth at a time from the start, keeping each call on one page: what came before the
// page that failed is kept.
static const size_t PAGE_DATA = 251;   // CONFIG_SPIFFS_PAGE_SIZE 256 less SPIFFS's 5-byte packed page header
static long spiffsRead(const char* path, void* dst, size_t len, uint8_t* how) {
  char full[40];
  snprintf(full, sizeof(full), "/spiffs%s", path);
  *how = READ_OK;
  int fd = open(full, O_RDONLY);
  if (fd < 0) {
    *how = errno == ENOENT ? READ_GONE : READ_FAILED;
    return 0;
  }
  size_t got = 0;
  while (got < len) {
    ssize_t r = read(fd, (uint8_t*)dst + got, len - got < PAGE_DATA ? len - got : PAGE_DATA);
    if (r < 0) *how = errno == ENOENT ? READ_GONE : READ_FAILED;
    if (r <= 0) break;   // 0: its end
    got += (size_t)r;
  }
  close(fd);
  return (long)got;
}

static bool spiffsRemove(const char* path) { return SPIFFS.remove(path); }
static bool spiffsRename(const char* from, const char* to) { return SPIFFS.rename(from, to); }
static const FileOps SPIFFS_FILES = { spiffsWrite, spiffsSize, spiffsRemove, spiffsRename, spiffsRead };

static bool writeFile(SwapFile& f, const void* src, size_t len) { return swapSave(SPIFFS_FILES, f, src, len); }

// At boot: finish a save that stopped part-way, read the file into dest (at most cap bytes) and check that it was all
// there and read (file_swap.h swapLoad); say so on serial when it wasn't. Returns the bytes read.
static long loadFile(SwapFile& f, void* dest, size_t cap) {
  long got = swapLoad(SPIFFS_FILES, f, dest, cap);
  char line[256];
  if (swapNote(f, got, line, sizeof(line))) Serial.println(line);
  return got;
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

// A whole /prefs is a v1 file (it ends at reserved) or longer, up to this firmware's (store.h Prefs).
static SwapFile prefs_file = { "/prefs", 1, offsetof(Prefs, auto_add), sizeof(Prefs), false, false, HOLD_NONE,
                                FILE_ABSENT, GONE_NONE, false, false };

void prefsLoad() {
  prefsDefaults();
  loadFile(prefs_file, &prefs, sizeof(prefs));   // a shorter (older) file leaves the newer fields at their defaults
  if (prefs.version != PREFS_VERSION) prefsDefaults();
  else if (prefs_file.resave) prefsSave();   // saved again now, not at the next change (file_swap.h resave)
}

static bool prefs_failed = false;   // the last save failed (storeNotSaving)

void prefsSave() {
  prefs_failed = !writeFile(prefs_file, &prefs, sizeof(prefs));
  if (prefs_failed) Serial.println("prefs save failed");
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

static bool quick_failed = false;   // the last save failed (storeNotSaving)
static SwapFile quick_file = { "/quick", sizeof(quick), 1, 1, false, false, HOLD_NONE, FILE_ABSENT, GONE_NONE,
                                false, false };

void quickLoad() {
  if (loadFile(quick_file, quick, sizeof(quick)) == (long)sizeof(quick)) {
    for (int i = 0; i < QUICK_COUNT; i++) quick[i][QUICK_LEN - 1] = 0;
    if (quick_file.resave) quickSave();   // saved again now, not at the next change (file_swap.h resave)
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
  quick_failed = !writeFile(quick_file, quick, sizeof(quick));
  if (quick_failed) Serial.println("quick save failed");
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

static SwapFile msgs_file = { "/msgs", sizeof(Msg), 0, MSG_LOG_SIZE, false, false, HOLD_NONE, FILE_ABSENT,
                               GONE_NONE, false, false };

void msgsLoad() {
  long n = loadFile(msgs_file, msgs, sizeof(msgs)) / (long)sizeof(Msg);   // its whole records
  int dropped = 0;
  for (long i = 0; i < n; i++) {
    if (msgLoaded(msgs[i])) msgs[msg_count++] = msgs[i];   // a damaged record is made safe, or dropped (msg_record.h)
    else dropped++;
  }
  if (dropped) Serial.printf("msgs: %d damaged records dropped\n", dropped);
  if (msgs_file.resave) msgsChanged();   // saved again soon (within 5 s), not at the next message (file_swap.h)
}

static void msgsSave(bool last) {   // last: no retry follows (power off)
  bool ok = writeFile(msgs_file, msgs, msg_count * sizeof(Msg));
  lazyAttempted(msgs_save, millis(), ok);   // unsaved until a save completes
  if (ok) return;
  Serial.printf("msgs save failed (%u of %u attempts)", (unsigned)msgs_save.failed, (unsigned)msgs_save.attempts);
  if (last) Serial.println();
  else Serial.printf(", next try in %u s\n", (unsigned)(LAZY_RETRY_MS / 1000));
}

// ---- housekeeping ----

void storeLoop() {
  if (lazyDue(msgs_save, millis())) msgsSave(false);
}

const LazySave& msgsSaveState() { return msgs_save; }
const char* msgsFileFlags() { return swapFlags(msgs_file); }

const char* storeNotSaving() {
  const char* names[] = { msgs_file.hold || msgs_save.failing ? "msgs" : NULL,
                          prefs_file.hold || prefs_failed ? "prefs" : NULL,
                          quick_file.hold || quick_failed ? "replies" : NULL };
  static char what[24];
  size_t n = 0;
  what[0] = 0;
  for (const char* name : names) {
    if (name) n += snprintf(what + n, sizeof(what) - n, "%s%s", n ? "+" : "", name);
  }
  return what;
}

void storeFlush() {
  if (msgs_save.unsaved) msgsSave(true);   // at once, even while a failed save waits for its retry
}

void storeWipe() {
  SPIFFS.format();
  ESP.restart();
}
