// Host tests for src/file_swap.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// A fake file system with fault injection. A power cut at any operation stops every later one (a write cut while it
// runs leaves part of the file); a failure makes one operation fail; a short write reports success but keeps less
// than was written (Arduino's buffered File::write and void close()). A fault hits either the operation at an index
// (the sweeps over every one) or the first operation of a kind on a file (the targeted tests, so that an added query
// can't move it onto another operation). After each, the device "reboots": the faults clear and swapRecover() runs,
// as msgsLoad() does at boot. Removing and renaming a file are modelled as atomic. The boot itself (swapLoad(), which
// names the file msgsLoad(), prefsLoad() and quickLoad() read) is faulted the same way.

#include <stdio.h>
#include <string.h>

#include "../../src/file_swap.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// ---- the fake file system: /msgs and /msgs.tmp (or another file and its temp file: base)

#define MAXLEN 64
struct FakeFile { bool exists; size_t len; char data[MAXLEN]; };
static FakeFile main_file, tmp_file;

static const char* OLD = "the old log, complete";
static const char* NEW = "the new log, longer than the old one";
static const char* OLDER = "an older complete log";   // the complete temp file of a swap that stopped (TMP_ONLY)

enum Fault { NONE, CUT, FAIL, SHORT_WRITE, LONG_WRITE };
enum Op { AT_INDEX, WRITE, SIZE, REMOVE, RENAME };
static Fault fault = NONE;
static Op fault_on = AT_INDEX;        // AT_INDEX: the fault hits operation number fault_op (a CUT: and every later
static int fault_op = -1;             // one); else the first operation of that kind on fault_path, after a write to
static const char* fault_path = NULL; // that file if fault_after_write
static bool fault_after_write = false;
static bool fault_used = false;       // a targeted fault has hit
static bool wrote_fault_path = false;
static int cut_at = -1;               // the operation a CUT hit
static int torn = -1;          // CUT on a write: bytes it wrote before the cut (-1: none, not even the file)
static int ops = 0;
static bool tmp_remove_fails = false;   // removing the temp file fails (with any fault above)
static bool write_fails_untouched = false;   // a write fails before it touches the file (it didn't open)
static bool renames_fail = false;   // every rename fails (a nearly full SPIFFS: one failed rename tends to repeat)
static bool only_copy_overwritten = false;   // a write changed the temp file while it was the only complete copy
static Op hit_kind = AT_INDEX;      // the kind of operation the fault hit (AT_INDEX: none yet)
static const char* base = "/msgs";   // the file the fake holds, with its temp file

static FakeFile* fileAt(const char* path) {
  size_t n = strlen(base);
  if (strcmp(path, base) == 0) return &main_file;
  if (strncmp(path, base, n) == 0 && strcmp(path + n, ".tmp") == 0) return &tmp_file;
  return NULL;   // any other name: the test crashes (ASan), as it should
}
static bool holds(const FakeFile& f, const char* text) {
  return f.exists && f.len == strlen(text) && memcmp(f.data, text, f.len) == 0;
}
static bool prefixOf(const FakeFile& f, const char* text) {
  return f.exists && f.len <= strlen(text) && memcmp(f.data, text, f.len) == 0;
}

// Whether the fault hits operation number op (call once per operation).
static bool hit(int op, Op kind, const char* path) {
  if (fault == NONE) return false;
  if (cut_at >= 0) return true;   // the power is off
  bool here = fault_on == AT_INDEX ? op == fault_op
                                   : !fault_used && kind == fault_on && strcmp(path, fault_path) == 0 &&
                                         (!fault_after_write || wrote_fault_path);
  if (here) fault_used = true;
  if (here) hit_kind = kind;
  if (here && fault == CUT) cut_at = op;
  return here;
}

static bool fakeWrite(const char* path, const void* src, size_t len) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  bool h = hit(op, WRITE, path);
  bool only_copy = f == &tmp_file && !main_file.exists && holds(tmp_file, OLDER);
  if (fault_path && strcmp(path, fault_path) == 0) wrote_fault_path = true;
  if (write_fails_untouched) return false;
  if (h && fault == CUT) {
    if (op == cut_at && torn >= 0) {
      if (only_copy) only_copy_overwritten = true;
      f->exists = true;
      f->len = (size_t)torn < len ? (size_t)torn : len;
      memcpy(f->data, src, f->len);
    }
    return false;
  }
  if (only_copy) only_copy_overwritten = true;
  f->exists = true;
  f->len = len;
  if (h && fault == FAIL) f->len = len / 2;   // failed part-way
  if (h && fault == SHORT_WRITE) f->len = len - 1;
  memcpy(f->data, src, f->len < len ? f->len : len);
  if (h && fault == LONG_WRITE) f->len = len + 3;   // not truncated: stale bytes after the new ones
  return !(h && fault == FAIL);
}
static long fakeSize(const char* path) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (hit(op, SIZE, path)) return -1;   // a cut device returns nothing; a failed query looks like no file
  return f->exists ? (long)f->len : -1;
}
static bool fakeRemove(const char* path) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (hit(op, REMOVE, path) || (tmp_remove_fails && f == &tmp_file) || !f->exists) return false;
  f->exists = false;
  return true;
}
static bool fakeRename(const char* from, const char* to) {
  int op = ops++;
  FakeFile* a = fileAt(from);
  FakeFile* b = fileAt(to);
  if (hit(op, RENAME, from) || renames_fail || !a->exists || b->exists) return false;   // not onto an existing file
  *b = *a;
  a->exists = false;
  return true;
}
static const FileOps FS = { fakeWrite, fakeSize, fakeRemove, fakeRename };

static void clearFaults() {
  fault = NONE;
  fault_on = AT_INDEX;
  fault_op = cut_at = torn = -1;
  fault_path = NULL;
  fault_after_write = fault_used = wrote_fault_path = false;
  tmp_remove_fails = write_fails_untouched = renames_fail = false;
  hit_kind = AT_INDEX;
  ops = 0;
}
static void faultAt(Fault f, int op) {   // the fault hits operation number op
  clearFaults();
  fault = f;
  fault_op = op;
}
static void faultOn(Fault f, Op kind, const char* path, bool after_write = false) {   // the first such operation
  clearFaults();
  fault = f;
  fault_on = kind;
  fault_path = path;
  fault_after_write = after_write;
}

static void setFile(FakeFile& f, const char* text) {
  f.exists = text != NULL;
  f.len = text ? strlen(text) : 0;
  if (text) memcpy(f.data, text, f.len);
}

// The states a save can start from: what the last boot or save left behind.
enum Start { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
static void start(Start s) {
  setFile(main_file, s == OLD_ONLY || s == OLD_AND_TORN_TMP ? OLD : NULL);
  setFile(tmp_file, s == OLD_AND_TORN_TMP ? "the new l" : s == TMP_ONLY ? OLDER : NULL);
  clearFaults();
  only_copy_overwritten = false;
}

// What the save (and any later recovery) may leave in /msgs: never less than the complete copy it started with.
static bool acceptable(Start s) {
  switch (s) {
    case OLD_ONLY:
    case OLD_AND_TORN_TMP: return holds(main_file, OLD) || holds(main_file, NEW);
    case TMP_ONLY:         return holds(main_file, OLDER) || holds(main_file, NEW);
    case NOTHING:          return !main_file.exists || prefixOf(main_file, NEW);   // no old copy to keep
  }
  return false;
}

static int opsOfCleanSave(Start s) {
  start(s);
  swapSave(FS, "/msgs", NEW, strlen(NEW));
  return ops;
}

static void reboot() {
  clearFaults();
  swapRecover(FS, "/msgs");
}

// ---- tests

static void testCleanSave() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    start(s);
    CHECK(swapSave(FS, "/msgs", NEW, strlen(NEW)));
    CHECK(holds(main_file, NEW) && !tmp_file.exists && !only_copy_overwritten);
    reboot();
    CHECK(holds(main_file, NEW) && !tmp_file.exists);
  }
}

// A power cut at every operation of a save (a write cut while running, after every amount of it), then a boot.
static void testPowerCutAnywhere() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  const int torns[] = { -1, 0, 1, 10, (int)strlen(NEW) - 1, (int)strlen(NEW) };
  for (Start s : starts) {
    int n = opsOfCleanSave(s);
    for (int k = 0; k <= n; k++) {
      for (int t : torns) {
        start(s);
        faultAt(CUT, k);
        torn = t;
        bool ok = swapSave(FS, "/msgs", NEW, strlen(NEW));
        CHECK(!ok || k == n);   // only a cut after the last operation can report success
        if (ok) CHECK(holds(main_file, NEW));
        CHECK(!only_copy_overwritten);
        reboot();
        CHECK(acceptable(s));
        CHECK(!tmp_file.exists);
        if (s == NOTHING && main_file.exists && !holds(main_file, NEW)) CHECK(t >= 0);   // only a torn first write
      }
    }
  }
}

// One failed operation (no cut): the save says so unless the file is in place, and nothing complete is lost.
static void testOneFailure() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    int n = opsOfCleanSave(s);
    for (int k = 0; k < n; k++) {
      start(s);
      faultAt(FAIL, k);
      bool ok = swapSave(FS, "/msgs", NEW, strlen(NEW));
      if (ok) CHECK(holds(main_file, NEW) && !tmp_file.exists);
      // the old file is still there, or the new one is complete in the temp file, or the earlier one still is
      bool kept = s == NOTHING || main_file.exists ||
                  (tmp_file.exists && (holds(tmp_file, NEW) || (s == TMP_ONLY && holds(tmp_file, OLDER))));
      CHECK(kept);
      reboot();
      CHECK(acceptable(s));
      CHECK(!tmp_file.exists);
    }
  }
}

// The write reports success but the file system kept less (a failed flush at close): the save fails, the old file
// stays, and the short temp file is gone. Without the size check this save would replace the log with a short one.
static void testShortWriteIsNotASave() {
  const Start starts[] = { OLD_ONLY, TMP_ONLY };
  for (Start s : starts) {
    int n = opsOfCleanSave(s);
    for (int k = 0; k < n; k++) {   // whichever operation is the temp file's write
      start(s);
      faultAt(SHORT_WRITE, k);
      bool ok = swapSave(FS, "/msgs", NEW, strlen(NEW));
      CHECK(!ok || holds(main_file, NEW));
      reboot();
      CHECK(acceptable(s));
    }
  }
  start(OLD_ONLY);
  faultOn(SHORT_WRITE, WRITE, "/msgs.tmp");
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(fault_used);
  CHECK(holds(main_file, OLD) && !tmp_file.exists);
}

// The write reports success but the file is longer than what was written (not truncated): not a save either.
static void testLongWriteIsNotASave() {
  start(OLD_ONLY);
  faultOn(LONG_WRITE, WRITE, "/msgs.tmp");
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(fault_used);
  CHECK(holds(main_file, OLD));
}

// Two faults: a temp file of exactly the new length is left over and can't be removed, and the new write fails
// before it touches it (the file didn't open). Its size matches, but it is not the new file: no save.
static void testStaleTmpOfTheSameLength() {
  char stale[MAXLEN];
  memset(stale, 'x', strlen(NEW));
  stale[strlen(NEW)] = 0;
  start(OLD_ONLY);
  setFile(tmp_file, stale);
  tmp_remove_fails = write_fails_untouched = true;
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(holds(main_file, OLD));
  reboot();
  CHECK(holds(main_file, OLD) && !tmp_file.exists);
}

// Recovery itself cut at any point, then another boot: still nothing complete lost.
static void testRecoveryCut() {
  const Start starts[] = { OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    for (int k = 0; k <= 3; k++) {
      start(s);
      faultAt(CUT, k);
      swapRecover(FS, "/msgs");
      reboot();
      CHECK(s == TMP_ONLY ? holds(main_file, OLDER) : holds(main_file, OLD));
      CHECK(!tmp_file.exists);
    }
  }
}

// Two saves in a row where the first stopped just before its rename: the second must not overwrite the only
// complete copy (the temp file) before finishing the first swap.
static void testSaveAfterStoppedSwap() {
  start(TMP_ONLY);   // the old file was removed, the complete temp file not yet renamed
  faultOn(FAIL, SIZE, "/msgs.tmp", true);   // the check of the new temp file, after its write
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(fault_used);
  CHECK(holds(main_file, OLDER) && !only_copy_overwritten);
}

// The same, when the first swap can't be finished: a save removed the old file and its rename failed, and renames
// keep failing (on a nearly full SPIFFS a rename doesn't garbage-collect, so one failure tends to repeat). The temp
// file is the only complete copy: whatever the next save's write would do (fail, be cut, succeed), it must not start.
// Nothing is lost; the next boot, or a save once renames work again, finishes the swap.
static void testRenameKeepsFailing() {
  const Fault writes[] = { FAIL, CUT, NONE };
  for (Fault w : writes) {
    start(TMP_ONLY);
    if (w != NONE) faultOn(w, WRITE, "/msgs.tmp");
    torn = 10;   // a cut write keeps its first 10 bytes
    renames_fail = true;
    CHECK(!swapRecover(FS, "/msgs"));   // the temp file is still the only copy
    CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
    CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));   // the retry, renames still failing
    CHECK(!only_copy_overwritten);
    CHECK(holds(tmp_file, OLDER) && !main_file.exists);   // untouched
    reboot();
    CHECK(holds(main_file, OLDER) && !tmp_file.exists);
  }
  start(TMP_ONLY);
  renames_fail = true;
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  renames_fail = false;   // something else freed space
  CHECK(swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(holds(main_file, NEW) && !tmp_file.exists && !only_copy_overwritten);
}

// ---- boot: swapLoad() names the file msgsLoad() (prefsLoad(), quickLoad()) reads
// The message log's records here are 3 bytes and it holds at most 12 of them: OLD and OLDER are 7 records, NEW 12.

#define REC 3
#define MAX_RECS 12
static char name[32];

// The boot: what swapLoad() names is read, as msgsLoad() does (whole records, up to MAX_RECS; a missing file reads
// nothing). Returns what was read into "RAM".
static long n_loaded;
static char ram[MAXLEN + 1];
static void boot() {
  n_loaded = swapLoad(FS, base, name, sizeof(name));
  ram[0] = 0;
  FakeFile* f = fileAt(name);
  if (n_loaded < 0 || !f->exists) return;
  size_t len = f->len / REC * REC;
  if (len > MAX_RECS * REC) len = MAX_RECS * REC;
  memcpy(ram, f->data, len);
  ram[len] = 0;
}
static bool namedTmp() { return strlen(name) == strlen(base) + 4 && strcmp(name + strlen(base), ".tmp") == 0; }

static void testLoadWhatRecoveryLeaves() {
  start(OLD_ONLY);
  boot();
  CHECK(strcmp(name, "/msgs") == 0 && n_loaded == (long)strlen(OLD) && strcmp(ram, OLD) == 0);
  start(NOTHING);
  boot();
  CHECK(strcmp(name, "/msgs") == 0 && n_loaded == -1 && ram[0] == 0);   // nothing saved yet: nothing to read
  start(OLD_AND_TORN_TMP);
  boot();
  CHECK(strcmp(name, "/msgs") == 0 && strcmp(ram, OLD) == 0 && !tmp_file.exists);   // never the torn temp file
  start(TMP_ONLY);
  boot();
  CHECK(strcmp(name, "/msgs") == 0 && strcmp(ram, OLDER) == 0 && !tmp_file.exists);   // renamed in, then read
  start(NOTHING);
  setFile(main_file, "");   // an empty log was saved (every conversation deleted)
  boot();
  CHECK(strcmp(name, "/msgs") == 0 && n_loaded == 0);
  renames_fail = true;      // ... and the same as the only copy, its rename failing
  setFile(tmp_file, "");
  main_file.exists = false;
  boot();
  CHECK(namedTmp() && n_loaded == 0 && tmp_file.exists);
}

// The state a save leaves when it removed the old file and its rename failed, and renames keep failing at boot: the
// temp file is the only complete log. The boot reads it where it is and leaves it alone; the saves that follow write
// nothing while renames fail (also at the next boot); once one works, the save finishes the swap and then saves the
// log in RAM, which holds the history it loaded. Before, the boot read the missing /msgs, started with an empty log,
// and that first save replaced the history with the messages since the boot.
static void testLoadWhenRenameKeepsFailing() {
  const char* LATER = "an older complete log, one more";   // the log in RAM: what was loaded, and a new message
  start(TMP_ONLY);
  renames_fail = true;
  boot();
  CHECK(namedTmp() && n_loaded == (long)strlen(OLDER) && strcmp(ram, OLDER) == 0);
  CHECK(holds(tmp_file, OLDER) && !main_file.exists);   // read in place: nothing removed, truncated or written
  char log[MAXLEN + 1];
  snprintf(log, sizeof(log), "%s%s", ram, LATER + strlen(OLDER));
  CHECK(!swapSave(FS, "/msgs", log, strlen(log)));      // renames still failing: the save writes nothing
  CHECK(!only_copy_overwritten && holds(tmp_file, OLDER));
  clearFaults();
  renames_fail = true;   // the next boot, renames still failing: the same
  boot();
  CHECK(namedTmp() && strcmp(ram, OLDER) == 0 && holds(tmp_file, OLDER) && !main_file.exists);
  renames_fail = false;   // something else freed space
  CHECK(swapSave(FS, "/msgs", log, strlen(log)));
  CHECK(holds(main_file, LATER) && !tmp_file.exists && !only_copy_overwritten);   // the history is kept
}

// The temp file left by a first save (no /msgs yet) that was cut: torn, the only copy. Recovery renames it in when it
// can, and the reader takes its whole records; when the rename fails, the boot reads the same records where it is.
// wholeRecords() says it is not a complete save, unless it was cut at a record boundary (a limit: no format change).
static void testLoadTornTmpWhenRenameFails() {
  const int torns[] = { 10, 9, 1, 0 };
  for (int t : torns) {
    start(NOTHING);
    tmp_file.exists = true;
    tmp_file.len = (size_t)t;
    memcpy(tmp_file.data, NEW, (size_t)t);
    renames_fail = true;
    boot();
    CHECK(namedTmp() && n_loaded == t);
    CHECK(strlen(ram) == (size_t)t / REC * REC && strncmp(ram, NEW, strlen(ram)) == 0);   // its whole records
    CHECK(tmp_file.exists && tmp_file.len == (size_t)t && !main_file.exists);              // untouched
    CHECK(wholeRecords(n_loaded, REC, MAX_RECS) == (t % REC == 0));
    CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
    CHECK(tmp_file.exists && tmp_file.len == (size_t)t);
  }
}

// Both files there: the torn temp file is never read, even when removing it fails (the next save replaces it) or a
// failed query makes recovery's rename run (it fails: SPIFFS won't rename onto an existing file).
static void testLoadBothPresent() {
  start(OLD_AND_TORN_TMP);
  tmp_remove_fails = true;
  boot();
  CHECK(strcmp(name, "/msgs") == 0 && strcmp(ram, OLD) == 0 && holds(main_file, OLD));
  start(OLD_AND_TORN_TMP);
  faultOn(FAIL, SIZE, "/msgs");   // recovery's check of /msgs
  boot();
  CHECK(fault_used && strcmp(name, "/msgs") == 0 && strcmp(ram, OLD) == 0 && holds(main_file, OLD));
}

// One failed operation or a power cut anywhere in the boot, for every start state, with renames working or not:
// nothing complete is lost, a temp file is read only when /msgs is gone, and what is read is the complete copy. The
// one exception, as before: a failed query of /msgs makes a missing file of it, and the boot reads nothing.
static void testLoadFaultAnywhere() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  const Fault faults[] = { FAIL, CUT };
  for (int rf = 0; rf < 2; rf++) {
    for (Start s : starts) {
      start(s);
      renames_fail = rf;
      boot();
      int n = ops;
      for (Fault fa : faults) {
        for (int k = 0; k < n; k++) {
          start(s);
          faultAt(fa, k);
          renames_fail = rf;
          boot();
          bool cut = fa == CUT;
          const char* complete = s == TMP_ONLY ? OLDER : s == NOTHING ? NULL : OLD;
          if (complete) CHECK(holds(main_file, complete) || holds(tmp_file, complete));   // still on flash
          if (namedTmp() && n_loaded >= 0 && !cut) CHECK(!main_file.exists);
          if (!cut && complete) CHECK(strcmp(ram, complete) == 0 || (ram[0] == 0 && hit_kind == SIZE));
          clearFaults();   // the next boot
          renames_fail = rf;
          boot();
          if (complete) CHECK(strcmp(ram, complete) == 0);
          if (!complete) CHECK(ram[0] == 0);
        }
      }
    }
  }
}

// /prefs and /quick are saved and loaded the same way (store.cpp).
static void testLoadOtherFile() {
  base = "/prefs";
  start(TMP_ONLY);
  renames_fail = true;
  boot();
  CHECK(strcmp(name, "/prefs.tmp") == 0 && strcmp(ram, OLDER) == 0 && holds(tmp_file, OLDER));
  CHECK(!swapSave(FS, "/prefs", NEW, strlen(NEW)) && holds(tmp_file, OLDER));
  renames_fail = false;
  CHECK(swapSave(FS, "/prefs", NEW, strlen(NEW)) && holds(main_file, NEW));
  base = "/msgs";
}

static void testWholeRecords() {
  CHECK(wholeRecords(0, REC, MAX_RECS));
  CHECK(wholeRecords(REC, REC, MAX_RECS));
  CHECK(wholeRecords(MAX_RECS * REC, REC, MAX_RECS));
  CHECK(!wholeRecords(MAX_RECS * REC + REC, REC, MAX_RECS));   // more than a save writes
  CHECK(!wholeRecords(REC + 1, REC, MAX_RECS));
  CHECK(!wholeRecords(REC - 1, REC, MAX_RECS));
  CHECK(!wholeRecords(-1, REC, MAX_RECS));
  CHECK(wholeRecords(96 * 188, 188, 96) && !wholeRecords(96 * 188 + 1, 188, 96) && !wholeRecords(97 * 188, 188, 96));
}

int main() {
  testCleanSave();
  testPowerCutAnywhere();
  testOneFailure();
  testShortWriteIsNotASave();
  testLongWriteIsNotASave();
  testStaleTmpOfTheSameLength();
  testRecoveryCut();
  testSaveAfterStoppedSwap();
  testRenameKeepsFailing();
  testLoadWhatRecoveryLeaves();
  testLoadWhenRenameKeepsFailing();
  testLoadTornTmpWhenRenameFails();
  testLoadBothPresent();
  testLoadFaultAnywhere();
  testLoadOtherFile();
  testWholeRecords();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
