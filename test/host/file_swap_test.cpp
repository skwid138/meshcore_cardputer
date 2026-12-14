// Host tests for src/file_swap.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// A fake file system with fault injection. A power cut at any operation stops every later one (a write cut while it
// runs leaves part of the file); a failure makes one operation fail; a short write reports success but keeps less
// than was written (Arduino's buffered File::write and void close()). A fault hits either the operation at an index
// (the sweeps over every one) or the first operation of a kind on a file (the targeted tests, so that an added query
// can't move it onto another operation). After each, the device "reboots": the faults clear and swapRecover() runs,
// as msgsLoad() does at boot. Removing and renaming a file are modelled as atomic.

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

static FakeFile* fileAt(const char* path) {
  if (strcmp(path, "/msgs") == 0) return &main_file;
  if (strcmp(path, "/msgs.tmp") == 0) return &tmp_file;
  return NULL;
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
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
