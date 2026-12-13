// Host tests for src/file_swap.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// A fake file system with fault injection. A power cut at any operation stops every later one (a write cut while it
// runs leaves part of the file); a failure makes one operation fail; a short write reports success but keeps less
// than was written (Arduino's buffered File::write and void close()). After each, the device "reboots": the faults
// clear and swapRecover() runs, as msgsLoad() does at boot. Removing and renaming a file are modelled as atomic.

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

// ---- the fake file system: /msgs and /msgs.tmp

#define MAXLEN 64
struct FakeFile { bool exists; size_t len; char data[MAXLEN]; };
static FakeFile main_file, tmp_file;

enum Fault { NONE, CUT, FAIL, SHORT_WRITE, LONG_WRITE };
static Fault fault = NONE;
static int fault_op = -1;      // the operation the fault hits (CUT: and every later one)
static int torn = -1;          // CUT on a write: bytes it wrote before the cut (-1: none, not even the file)
static int ops = 0;
static bool tmp_remove_fails = false;   // removing the temp file fails (with any fault above)
static bool write_fails_untouched = false;   // a write fails before it touches the file (it didn't open)

static FakeFile* fileAt(const char* path) {
  if (strcmp(path, "/msgs") == 0) return &main_file;
  if (strcmp(path, "/msgs.tmp") == 0) return &tmp_file;
  return NULL;
}
static bool hit(int op) { return fault != NONE && (fault == CUT ? op >= fault_op : op == fault_op); }

static bool fakeWrite(const char* path, const void* src, size_t len) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (write_fails_untouched) return false;
  if (hit(op) && fault == CUT) {
    if (op == fault_op && torn >= 0) {
      f->exists = true;
      f->len = (size_t)torn < len ? (size_t)torn : len;
      memcpy(f->data, src, f->len);
    }
    return false;
  }
  f->exists = true;
  f->len = len;
  if (hit(op) && fault == FAIL) f->len = len / 2;   // failed part-way
  if (hit(op) && fault == SHORT_WRITE) f->len = len - 1;
  memcpy(f->data, src, f->len < len ? f->len : len);
  if (hit(op) && fault == LONG_WRITE) f->len = len + 3;   // not truncated: stale bytes after the new ones
  return !(hit(op) && fault == FAIL);
}
static long fakeSize(const char* path) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (hit(op)) return -1;   // a cut device returns nothing; a failed query looks like no file
  return f->exists ? (long)f->len : -1;
}
static bool fakeRemove(const char* path) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (hit(op) || (tmp_remove_fails && f == &tmp_file) || !f->exists) return false;
  f->exists = false;
  return true;
}
static bool fakeRename(const char* from, const char* to) {
  int op = ops++;
  FakeFile* a = fileAt(from);
  FakeFile* b = fileAt(to);
  if (hit(op) || !a->exists || b->exists) return false;   // SPIFFS can't rename onto an existing file
  *b = *a;
  a->exists = false;
  return true;
}
static const FileOps FS = { fakeWrite, fakeSize, fakeRemove, fakeRename };

static void setFile(FakeFile& f, const char* text) {
  f.exists = text != NULL;
  f.len = text ? strlen(text) : 0;
  if (text) memcpy(f.data, text, f.len);
}
static bool holds(const FakeFile& f, const char* text) {
  return f.exists && f.len == strlen(text) && memcmp(f.data, text, f.len) == 0;
}
static bool prefixOf(const FakeFile& f, const char* text) {
  return f.exists && f.len <= strlen(text) && memcmp(f.data, text, f.len) == 0;
}

static const char* OLD = "the old log, complete";
static const char* NEW = "the new log, longer than the old one";
static const char* OLDER = "an older complete log";

// The states a save can start from: what the last boot or save left behind.
enum Start { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
static void start(Start s) {
  setFile(main_file, s == OLD_ONLY || s == OLD_AND_TORN_TMP ? OLD : NULL);
  setFile(tmp_file, s == OLD_AND_TORN_TMP ? "the new l" : s == TMP_ONLY ? OLDER : NULL);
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
  fault = NONE;
  ops = 0;
  swapSave(FS, "/msgs", NEW, strlen(NEW));
  return ops;
}

static void reboot() {
  fault = NONE;
  tmp_remove_fails = write_fails_untouched = false;
  ops = 0;
  swapRecover(FS, "/msgs");
}

// ---- tests

static void testCleanSave() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    start(s);
    fault = NONE;
    CHECK(swapSave(FS, "/msgs", NEW, strlen(NEW)));
    CHECK(holds(main_file, NEW) && !tmp_file.exists);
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
        fault = CUT;
        fault_op = k;
        torn = t;
        ops = 0;
        bool ok = swapSave(FS, "/msgs", NEW, strlen(NEW));
        CHECK(!ok || k == n);   // only a cut after the last operation can report success
        if (ok) CHECK(holds(main_file, NEW));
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
      fault = FAIL;
      fault_op = k;
      ops = 0;
      bool ok = swapSave(FS, "/msgs", NEW, strlen(NEW));
      if (ok) CHECK(holds(main_file, NEW) && !tmp_file.exists);
      bool kept = s == NOTHING || main_file.exists || (tmp_file.exists && holds(tmp_file, NEW));
      CHECK(kept);   // the old file is still there, or the new one is complete in the temp file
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
      fault = SHORT_WRITE;
      fault_op = k;
      ops = 0;
      bool ok = swapSave(FS, "/msgs", NEW, strlen(NEW));
      CHECK(!ok || holds(main_file, NEW));
      reboot();
      CHECK(acceptable(s));
    }
  }
  start(OLD_ONLY);
  fault = SHORT_WRITE;
  fault_op = 1;   // the temp file's write: after the check for an unfinished earlier save (there is none)
  ops = 0;
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(holds(main_file, OLD) && !tmp_file.exists);
}

// The write reports success but the file is longer than what was written (not truncated): not a save either.
static void testLongWriteIsNotASave() {
  start(OLD_ONLY);
  fault = LONG_WRITE;
  fault_op = 1;
  ops = 0;
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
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
  fault = NONE;
  tmp_remove_fails = write_fails_untouched = true;
  ops = 0;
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
      fault = CUT;
      fault_op = k;
      torn = -1;
      ops = 0;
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
  fault = FAIL;
  fault_op = 4;      // the new temp file's size check (after the recovery's two size queries and its rename)
  ops = 0;
  CHECK(!swapSave(FS, "/msgs", NEW, strlen(NEW)));
  CHECK(holds(main_file, OLDER));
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
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
