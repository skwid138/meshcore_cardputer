// Host tests for src/file_swap.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// A fake file system with fault injection. A power cut at any operation stops every later one (a write cut while it
// runs leaves part of the file); a failure makes one operation fail (a size query then can't tell, a read stops
// short, a write keeps part of it); a short write reports success but keeps less than was written (Arduino's
// buffered File::write and void close()). A fault hits either the operation at an index (the sweeps over every one)
// or the first operation of a kind on a file (the targeted tests, so that an added query can't move it onto another
// operation). After each, the device "reboots": the faults clear and swapLoad() runs, as the boot does. A rename is
// two steps, as on SPIFFS (the new name's header, then the old one deleted): a cut or a failure between leaves two
// names of one file ("twins"), and removing or truncating either deletes the data both name: the other is then listed
// with its data gone (read: READ_GONE). A remove cut part-way has hidden its name and deleted the data from the end.
// SPIFFS's garbage collection is modelled where it changes what a read says: a cut while it moved a page of a file
// (inside a save's write, or another file's) leaves the file reading as missing from that page with its data whole on
// flash (relocated: READ_GONE, the same as data gone), until a later collection relinks them (heal); and a completed
// collection splits two names of one file, one of them then reading as missing (split). The boot itself is faulted the
// same way, and so are sequences of saves and boots of a message log (the log model at the end), exhaustively for two
// sessions and seeded for longer ones.

#include <stdio.h>
#include <stdlib.h>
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
struct FakeFile {
  bool exists;
  size_t len;
  char data[MAXLEN];
  size_t readable;   // readable < len: reads stop there as READ_GONE; the data after it are gone, unless relocated
  bool relocated;    // ... they are whole on flash (an interrupted page move): a later collection relinks them
};
static FakeFile main_file, tmp_file;
static bool twins = false;          // main_file and tmp_file are two names of one file (a rename cut part-way)
static bool exposed = false;        // twins' data were deleted by a save that hasn't completed: the log is only in RAM
static bool atomic_rename = false;  // the earlier probe's model (testThreeSessionSweep)
static FakeFile* shared = NULL;     // written while it had a twin: still one object with the twin's name, so removing
                                    // that name may delete the new data too (SPIFFS: same object id; pessimistic)
static int gc_off = -1;             // a CUT on a write of one file hits the collection moving the other's page at this
                                    // byte: that file is relocated from there (-1: no collection)

static const char* OLD = "the old log, complete";
static const char* NEW = "the new log, longer than the old one";
static const char* OLDER = "an older complete log";   // the complete temp file of a swap that stopped (TMP_ONLY)

enum Fault { NONE, CUT, FAIL, SHORT_WRITE, LONG_WRITE };
enum Op { AT_INDEX, WRITE, SIZE, REMOVE, RENAME, READ };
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
static int tmp_size_fails = 0;      // the next N size queries of an existing temp file fail (with any fault above)
static bool read_short_ok = false;  // reads stop at half, with no error said
static bool read_fails_open = false;   // every read fails to open its file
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
  return f.exists && f.readable == f.len && f.len == strlen(text) && memcmp(f.data, text, f.len) == 0;
}
static bool prefixOf(const FakeFile& f, const char* text) {
  return f.exists && f.readable == f.len && f.len <= strlen(text) && memcmp(f.data, text, f.len) == 0;
}
static bool same(const FakeFile& a, const FakeFile& b) {
  return a.exists == b.exists && (!a.exists || (a.len == b.len && a.readable == b.readable &&
                                                a.relocated == b.relocated && memcmp(a.data, b.data, a.len) == 0));
}
static FakeFile& otherOf(const FakeFile* f) { return f == &main_file ? tmp_file : main_file; }
static void loseTwin(const FakeFile* f, size_t keep) {   // f's twin loses its data (from the end, keep bytes left)
  if (shared == &otherOf(f)) {   // f is the name the shared object was written under before: its data go
    shared->readable = 0;
    shared = NULL;
  }
  if (!twins) return;
  FakeFile& o = otherOf(f);
  o.readable = keep < o.readable ? keep : o.readable;
  twins = false;
  exposed = true;
}
static void writeOverTwin(FakeFile* f) {   // opened with truncation: the data its twin names are deleted
  if (twins) shared = f;
  loseTwin(f, 0);
}
// The collection moved f's page at byte off and was cut before it rewrote f's index: f reads as missing from there,
// its data whole on flash. Two names of one file: see split().
static void relocate(FakeFile& f, size_t off) {
  if (!f.exists || twins || f.relocated || f.readable < f.len || off >= f.len) return;
  f.readable = off;
  f.relocated = true;
}
static void heal() {   // a later collection relinked them
  FakeFile* both[] = { &main_file, &tmp_file };
  for (FakeFile* f : both) {
    if (!f->relocated) continue;
    f->readable = f->len;
    f->relocated = false;
  }
}
// Two names of one file, and a completed collection moved the page at byte off and rewrote the other name's index:
// stale reads as missing from there, the other name whole; still one file's names (removing either deletes the data
// both name).
static void split(FakeFile& stale, size_t off) {
  if (!twins || off >= stale.len || stale.readable < stale.len) return;
  stale.readable = off;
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
    if (op == cut_at && gc_off >= 0) relocate(otherOf(f), (size_t)gc_off);   // the collection ran in this write
    if (op == cut_at && torn >= 0) {
      if (only_copy) only_copy_overwritten = true;
      writeOverTwin(f);
      f->exists = true;
      f->len = (size_t)torn < len ? (size_t)torn : len;
      f->readable = f->len;
      f->relocated = false;
      memcpy(f->data, src, f->len);
    }
    return false;
  }
  if (only_copy) only_copy_overwritten = true;
  writeOverTwin(f);
  f->exists = true;
  f->len = len;
  if (h && fault == FAIL) f->len = len / 2;   // failed part-way
  if (h && fault == SHORT_WRITE) f->len = len - 1;
  memcpy(f->data, src, f->len < len ? f->len : len);
  if (h && fault == LONG_WRITE) f->len = len + 3;   // not truncated: stale bytes after the new ones
  f->readable = f->len;
  f->relocated = false;
  return !(h && fault == FAIL);
}
static long fakeSize(const char* path) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (hit(op, SIZE, path)) return FILE_UNKNOWN;   // a failed query (or a cut device) can't tell
  if (tmp_size_fails > 0 && f == &tmp_file && f->exists) {
    tmp_size_fails--;
    return FILE_UNKNOWN;
  }
  return f->exists ? (long)f->len : FILE_ABSENT;
}
static bool fakeRemove(const char* path) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  if (hit(op, REMOVE, path)) {
    if (fault == CUT && op == cut_at && torn >= 0 && f->exists) {   // cut part-way: the name is already hidden, and
      f->exists = false;                                             // the data deleted from the end, torn bytes left
      loseTwin(f, (size_t)torn);
    }
    return false;
  }
  if ((tmp_remove_fails && f == &tmp_file) || !f->exists) return false;
  f->exists = false;
  loseTwin(f, 0);
  return true;
}
static bool fakeRename(const char* from, const char* to) {
  int op = ops++;
  FakeFile* a = fileAt(from);
  FakeFile* b = fileAt(to);
  if (hit(op, RENAME, from) || renames_fail || !a->exists || b->exists) return false;   // not onto an existing file
  *b = *a;   // the new name's header
  if (shared == a) shared = b;
  if (!atomic_rename && hit(ops++, RENAME, from)) {   // cut or failed before the old header was deleted
    twins = true;
    return false;
  }
  a->exists = false;
  return true;
}
static long fakeRead(const char* path, void* dst, size_t len, uint8_t* how) {
  int op = ops++;
  FakeFile* f = fileAt(path);
  bool h = hit(op, READ, path);
  *how = READ_OK;
  if ((h && fault == CUT) || read_fails_open) {
    *how = READ_FAILED;
    return 0;
  }
  if (!f->exists) {
    *how = READ_GONE;
    return 0;
  }
  size_t n = f->len < len ? f->len : len;
  if (h) {   // a read error part-way: what came before it
    n = (f->readable < n ? f->readable : n) / 2;
    *how = READ_FAILED;
  } else if (f->readable < n) {   // its data are gone from there on
    n = f->readable;
    *how = READ_GONE;
  } else if (read_short_ok) {
    n /= 2;
  }
  memcpy(dst, f->data, n);
  return (long)n;
}
static const FileOps FS = { fakeWrite, fakeSize, fakeRemove, fakeRename, fakeRead };

static void clearFaults() {
  fault = NONE;
  fault_on = AT_INDEX;
  fault_op = cut_at = torn = gc_off = -1;
  fault_path = NULL;
  fault_after_write = fault_used = wrote_fault_path = false;
  tmp_remove_fails = write_fails_untouched = renames_fail = read_fails_open = read_short_ok = false;
  tmp_size_fails = 0;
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
static void powerOn() {   // after a cut: the power is back; lasting conditions (renames_fail) stay
  if (fault == CUT) fault = NONE;
  cut_at = -1;
  ops = 0;
}

static void setFile(FakeFile& f, const char* text) {
  f.exists = text != NULL;
  f.len = text ? strlen(text) : 0;
  f.readable = f.len;
  f.relocated = false;
  if (text) memcpy(f.data, text, f.len);
  twins = false;
  shared = NULL;
}
static void setTwins(const char* text) {   // a rename cut between its two steps: /msgs and /msgs.tmp, one file
  setFile(main_file, text);
  setFile(tmp_file, text);
  twins = true;
}

static SwapFile fileOf(const char* path, size_t rec, uint16_t min, uint16_t max) {
  SwapFile f = { path, rec, min, max, false, false, HOLD_NONE, FILE_ABSENT, GONE_NONE, false, false };
  return f;
}

// ---- saves. Here any length is a whole save (records of 1 byte); the boot tests below use records.

static SwapFile sf;   // the session's file: what its boot found (here: /msgs, whole)

// The states a save can start from: what the last boot or save left behind.
enum Start { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
static void start(Start s) {
  setFile(main_file, s == OLD_ONLY || s == OLD_AND_TORN_TMP ? OLD : NULL);
  setFile(tmp_file, s == OLD_AND_TORN_TMP ? "the new l" : s == TMP_ONLY ? OLDER : NULL);
  clearFaults();
  only_copy_overwritten = exposed = false;
  sf = fileOf(base, 1, 0, MAXLEN);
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
  swapSave(FS, sf, NEW, strlen(NEW));
  return ops;
}

static SwapFile rb;            // what the last reboot() found
static char rb_buf[MAXLEN + 1];
static long rb_got;
static void reboot() {   // the faults clear and the boot finishes what a save left (swapLoad, as store.cpp's loads)
  clearFaults();
  rb = fileOf(base, 1, 0, MAXLEN);
  rb_got = swapLoad(FS, rb, rb_buf, MAXLEN);
  rb_buf[rb_got > 0 ? rb_got : 0] = 0;
  exposed = false;   // the RAM of the session before is gone
}
// From what the last reboot() read, with no faults: a save of it and one more byte completes, and the next boot reads
// that (the boot left nothing that blocks the saves).
static bool savesResume() {
  char log[MAXLEN + 1];
  snprintf(log, sizeof(log), "%s+", rb_buf);
  clearFaults();
  bool ok = !rb.hold && swapSave(FS, rb, log, strlen(log));
  reboot();
  return ok && !rb.hold && strcmp(rb_buf, log) == 0;
}

static void testCleanSave() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    start(s);
    CHECK(swapSave(FS, sf, NEW, strlen(NEW)));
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
        bool ok = swapSave(FS, sf, NEW, strlen(NEW));
        CHECK(!ok || k == n);   // only a cut after the last operation can report success
        if (ok) CHECK(holds(main_file, NEW));
        CHECK(!only_copy_overwritten);
        reboot();
        CHECK(acceptable(s));
        if (s == NOTHING && main_file.exists && !holds(main_file, NEW)) CHECK(t >= 0);   // only a torn first write
        CHECK(!rb.hold && (s == NOTHING || rb_got > 0));
        CHECK(savesResume());
      }
    }
  }
}

// One failed operation (no cut): the save says so unless the file is in place, and nothing complete is lost. A failed
// size query can't tell, so a temp file that may be the only copy is kept: the save writes nothing over it.
static void testOneFailure() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    int n = opsOfCleanSave(s);
    for (int k = 0; k < n; k++) {
      start(s);
      faultAt(FAIL, k);
      bool ok = swapSave(FS, sf, NEW, strlen(NEW));
      if (ok) CHECK(holds(main_file, NEW) && !tmp_file.exists);
      // the old file is still there, or the new one is complete in the temp file, or the earlier one still is
      bool kept = s == NOTHING || main_file.exists ||
                  (tmp_file.exists && (holds(tmp_file, NEW) || (s == TMP_ONLY && holds(tmp_file, OLDER))));
      CHECK(kept);
      CHECK(!only_copy_overwritten);
      reboot();
      CHECK(acceptable(s));
      CHECK(savesResume());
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
      bool ok = swapSave(FS, sf, NEW, strlen(NEW));
      CHECK(!ok || holds(main_file, NEW));
      reboot();
      CHECK(acceptable(s));
    }
  }
  start(OLD_ONLY);
  faultOn(SHORT_WRITE, WRITE, "/msgs.tmp");
  CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
  CHECK(fault_used);
  CHECK(holds(main_file, OLD) && !tmp_file.exists);
}

// The write reports success but the file is longer than what was written (not truncated): not a save either.
static void testLongWriteIsNotASave() {
  start(OLD_ONLY);
  faultOn(LONG_WRITE, WRITE, "/msgs.tmp");
  CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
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
  CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
  CHECK(holds(main_file, OLD));
  reboot();
  CHECK(holds(main_file, OLD) && strcmp(rb_buf, OLD) == 0);
  CHECK(savesResume());
}

// The boot's recovery itself cut at any point, then another boot: still nothing complete lost.
static void testRecoveryCut() {
  const Start starts[] = { OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    for (int k = 0; k <= 4; k++) {
      start(s);
      faultAt(CUT, k);
      SwapFile b = fileOf(base, 1, 0, MAXLEN);
      char buf[MAXLEN];
      swapLoad(FS, b, buf, sizeof(buf));
      reboot();
      CHECK(s == TMP_ONLY ? holds(main_file, OLDER) : holds(main_file, OLD));
      CHECK(strcmp(rb_buf, s == TMP_ONLY ? OLDER : OLD) == 0 && !rb.hold);
      CHECK(savesResume());
    }
  }
}

// Two saves in a row where the first stopped just before its rename: the second must not overwrite the only
// complete copy (the temp file) before finishing the first swap.
static void testSaveAfterStoppedSwap() {
  start(TMP_ONLY);   // the old file was removed, the complete temp file not yet renamed
  faultOn(FAIL, SIZE, "/msgs.tmp", true);   // the check of the new temp file, after its write
  CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
  CHECK(fault_used);
  CHECK(holds(main_file, OLDER) && !only_copy_overwritten);
}

// The same, when the first swap can't be finished: a save removed the old file and its rename failed, and renames
// keep failing (on a nearly full SPIFFS a rename doesn't garbage-collect, so one failure tends to repeat). The temp
// file is the only complete copy: whatever the next save's write would do (fail, be cut, succeed), it must not start.
// The next boot, or a save once renames work again, finishes the swap (and the boot reads it first: tests below).
static void testRenameKeepsFailing() {
  const Fault writes[] = { FAIL, CUT, NONE };
  for (Fault w : writes) {
    start(TMP_ONLY);
    if (w != NONE) faultOn(w, WRITE, "/msgs.tmp");
    torn = 10;   // a cut write keeps its first 10 bytes
    renames_fail = true;
    CHECK(!swapRecover(FS, sf));   // the temp file is still the only copy
    CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
    CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));   // the retry, renames still failing
    CHECK(!only_copy_overwritten);
    CHECK(holds(tmp_file, OLDER) && !main_file.exists);   // untouched
    reboot();
    CHECK(holds(main_file, OLDER) && !tmp_file.exists);
  }
  start(TMP_ONLY);
  renames_fail = true;
  CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
  renames_fail = false;   // something else freed space
  CHECK(swapSave(FS, sf, NEW, strlen(NEW)));
  CHECK(holds(main_file, NEW) && !tmp_file.exists && !only_copy_overwritten);
}

// A size query that fails is not "no such file". In-session, the temp file is the only copy (a save removed the old
// file and its rename failed); the next save's query of it, or of the file, fails: the save writes nothing. Before,
// the failed query read as "nothing to recover", the save wrote over the only copy, and a power cut during that
// write left a torn file in its place (two faults: a failed query, then a cut).
static void testFailedQueryKeepsTheOnlyCopy() {
  const char* paths[] = { "/msgs.tmp", "/msgs" };
  for (const char* p : paths) {
    start(TMP_ONLY);
    faultOn(FAIL, SIZE, p);
    CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
    CHECK(fault_used && !only_copy_overwritten && holds(tmp_file, OLDER) && !main_file.exists);
    reboot();
    CHECK(holds(main_file, OLDER));
  }
  start(TMP_ONLY);   // the double fault: the query fails, and the write it would start is cut after 2 bytes
  faultOn(CUT, WRITE, "/msgs.tmp");
  torn = 2;
  tmp_size_fails = 1;
  CHECK(!swapSave(FS, sf, NEW, strlen(NEW)));
  CHECK(!fault_used && !only_copy_overwritten && holds(tmp_file, OLDER));   // no write started
  reboot();
  CHECK(holds(main_file, OLDER));
}

// ---- boot: swapLoad() finds, reads and checks the file msgsLoad() (prefsLoad(), quickLoad()) loads.
// The message log's records here are 3 bytes and it holds at most 12 of them: OLD and OLDER are 7 records, NEW 12.

#define REC 3
#define MAX_RECS 12
static SwapFile bf;   // what the last boot() found: the session's file, for its saves
static long got;
static char ram[MAXLEN + 1];

// The boot: swapLoad() reads into a buffer of MAX_RECS records; "RAM" keeps the whole records, as msgsLoad() does.
static void boot() {
  bf = fileOf(base, REC, 0, MAX_RECS);
  char buf[MAX_RECS * REC];
  got = swapLoad(FS, bf, buf, sizeof(buf));
  size_t len = (size_t)got / REC * REC;
  memcpy(ram, buf, len);
  ram[len] = 0;
}
static bool saveTouchesNothing() {   // a held session's save: fails before any operation on the flash
  int before = ops;
  FakeFile m = main_file, t = tmp_file;
  bool ok = swapSave(FS, bf, NEW, strlen(NEW));
  return !ok && ops == before && same(m, main_file) && same(t, tmp_file);
}
static void putTorn(int len) {   // the first save, cut while it wrote its temp file: a prefix of NEW, the only copy
  setFile(main_file, NULL);
  setFile(tmp_file, NULL);
  tmp_file.exists = true;
  tmp_file.len = tmp_file.readable = (size_t)len;
  tmp_file.relocated = false;
  memcpy(tmp_file.data, NEW, (size_t)len);
}

static void testLoadWhatRecoveryLeaves() {
  start(OLD_ONLY);
  boot();
  CHECK(!bf.in_tmp && !bf.part && !bf.hold && bf.size == (long)strlen(OLD) && strcmp(ram, OLD) == 0);
  start(NOTHING);
  boot();
  CHECK(!bf.in_tmp && !bf.hold && bf.size == FILE_ABSENT && ram[0] == 0);   // nothing saved yet: nothing to read
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW));         // and the first save goes through
  start(OLD_AND_TORN_TMP);
  boot();
  CHECK(!bf.in_tmp && !bf.renamed && strcmp(ram, OLD) == 0);   // never the torn temp file
  CHECK(holds(tmp_file, "the new l") && holds(main_file, OLD));   // left for the next save: it may be /msgs's twin
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW) && !tmp_file.exists);
  start(TMP_ONLY);
  boot();
  CHECK(!bf.in_tmp && !bf.part && bf.renamed && strcmp(ram, OLDER) == 0 && holds(main_file, OLDER) &&
        !tmp_file.exists);
  start(NOTHING);
  setFile(main_file, "");   // an empty log was saved (every conversation deleted)
  boot();
  CHECK(!bf.in_tmp && !bf.part && !bf.hold && bf.size == 0 && got == 0);
  renames_fail = true;      // ... and the same as the only copy, its rename failing
  setFile(tmp_file, "");
  main_file.exists = false;
  boot();
  CHECK(bf.in_tmp && !bf.part && bf.size == 0 && tmp_file.exists);
}

// The state a save leaves when it removed the old file and its rename failed, and renames keep failing at boot: the
// temp file is the only complete log. The boot reads it where it is and leaves it alone; the saves that follow write
// nothing while renames fail (also at the next boot); once one works, the save finishes the swap and then saves the
// log in RAM, which holds the history it loaded. Before, the boot read the missing /msgs, started with an empty log,
// and that first save replaced the history with the messages since the boot.
static void testLoadWhenRenameKeepsFailing() {
  const char* LATER = "an older complete log+1+";   // the log in RAM: what was loaded, and a new message
  start(TMP_ONLY);
  renames_fail = true;
  boot();
  CHECK(bf.in_tmp && !bf.part && !bf.hold && bf.size == (long)strlen(OLDER) && strcmp(ram, OLDER) == 0);
  CHECK(holds(tmp_file, OLDER) && !main_file.exists);   // read in place: nothing removed, truncated or written
  CHECK(bf.resave);   // a save at once: if the rename failed after its first step, /msgs is the temp file's twin
  CHECK(strcmp(swapFlags(bf), " only-in-tmp") == 0);
  char log[MAXLEN + 1];
  snprintf(log, sizeof(log), "%s%s", ram, LATER + strlen(OLDER));
  CHECK(!swapSave(FS, bf, log, strlen(log)));           // renames still failing: the save writes nothing
  CHECK(!only_copy_overwritten && holds(tmp_file, OLDER));
  clearFaults();
  renames_fail = true;   // the next boot, renames still failing: the same
  boot();
  CHECK(bf.in_tmp && strcmp(ram, OLDER) == 0 && holds(tmp_file, OLDER) && !main_file.exists);
  renames_fail = false;   // something else freed space
  CHECK(swapSave(FS, bf, log, strlen(log)));
  CHECK(holds(main_file, LATER) && !tmp_file.exists && !only_copy_overwritten);   // the history is kept
  CHECK(!bf.in_tmp && strcmp(swapFlags(bf), "") == 0);
}

// The temp file is the only copy but not the size of a whole save: torn (the first save cut while it was written).
// It is never renamed in at boot, renames working or not: read where it is (its whole records, unchecked; the boot
// line and the health line say so) and kept. Only the session that read it to its end can replace it: its first save
// renames it in and at once replaces it with the log in RAM, which holds what was read. A power cut anywhere in that
// save, or a session that didn't read it, loses none of it. (Cut exactly at a record boundary it passes as a whole
// save: a limit of sizes.)
static void testPartialTmpIsNeverRenamedIn() {
  const int torns[] = { 10, 1, 2, 35 };
  for (int t : torns) {
    for (int rf = 0; rf < 2; rf++) {
      start(NOTHING);
      putTorn(t);
      FakeFile partial = tmp_file;
      renames_fail = rf;
      boot();
      CHECK(bf.in_tmp && bf.part && !bf.hold && !bf.resave && bf.size == t && got == t);
      CHECK(strlen(ram) == (size_t)t / REC * REC && strncmp(ram, NEW, strlen(ram)) == 0);   // its whole records
      CHECK(same(tmp_file, partial) && !main_file.exists);                                  // untouched
      CHECK(strcmp(swapFlags(bf), " only-in-tmp partial") == 0);
      SwapFile other = fileOf(base, REC, 0, MAX_RECS);   // a session that didn't read it can't replace it
      CHECK(!swapSave(FS, other, NEW, strlen(NEW)) && same(tmp_file, partial));
      clearFaults();
      renames_fail = rf;
      CHECK(swapSave(FS, bf, NEW, strlen(NEW)) == !rf);   // the log in RAM: what was read, then more (NEW)
      if (rf) CHECK(same(tmp_file, partial) && !main_file.exists);
      if (!rf) CHECK(holds(main_file, NEW) && !tmp_file.exists && strcmp(swapFlags(bf), "") == 0);
    }
    start(NOTHING);   // the save renames it in and then its write fails: in /msgs now, still what was read
    putTorn(t);
    boot();
    faultOn(FAIL, WRITE, "/msgs.tmp");
    CHECK(!swapSave(FS, bf, NEW, strlen(NEW)) && fault_used);
    CHECK(!tmp_file.exists && prefixOf(main_file, NEW) && main_file.len == (size_t)t);
    CHECK(strcmp(swapFlags(bf), " partial") == 0);
    for (int k = 0; k <= 9; k++) {   // that save cut at every operation: what was read is still on flash
      start(NOTHING);
      putTorn(t);
      boot();
      char was[MAXLEN + 1];
      snprintf(was, sizeof(was), "%s", ram);
      faultAt(CUT, k);
      torn = 2;
      bool ok = swapSave(FS, bf, NEW, strlen(NEW));
      clearFaults();
      boot();
      CHECK(strncmp(ram, was, strlen(was)) == 0);   // still read (the same records, or the new log after them)
      if (ok) CHECK(strcmp(ram, NEW) == 0);
    }
  }
  start(NOTHING);   // a session whose temp file changed since its boot read it: not renamed in
  setFile(tmp_file, "the new l+");
  boot();
  CHECK(bf.in_tmp && bf.part);
  setFile(tmp_file, "the new l++");
  CHECK(!swapSave(FS, bf, NEW, strlen(NEW)) && holds(tmp_file, "the new l++"));
  start(NOTHING);   // nor by a session that read a partial /msgs of the same size: it didn't read this file
  setFile(main_file, "the new l+");
  boot();
  CHECK(!bf.in_tmp && bf.part);
  setFile(main_file, NULL);
  setFile(tmp_file, "0123456789");
  CHECK(!swapSave(FS, bf, NEW, strlen(NEW)) && holds(tmp_file, "0123456789"));
}

// The only copy bigger than a save writes (not ours): its first records are read, and it is kept, whole, with every
// save of the session held. /msgs itself that big is read up to what the log holds, as before (part says so).
static void testOversizedOnlyCopyIsKept() {
  const char* BIG = "the new log, longer than the old one, and more";   // 46 bytes, more than 12 records
  for (int rf = 0; rf < 2; rf++) {
    start(NOTHING);
    setFile(tmp_file, BIG);
    renames_fail = rf;
    boot();
    CHECK(bf.in_tmp && bf.part && bf.hold == HOLD_EXTRA && got == MAX_RECS * REC && strncmp(ram, BIG, got) == 0);
    clearFaults();
    CHECK(saveTouchesNothing());
    CHECK(holds(tmp_file, BIG) && !main_file.exists);
    CHECK(strcmp(swapFlags(bf), " only-in-tmp partial held") == 0);
  }
  start(NOTHING);
  setFile(main_file, BIG);
  boot();
  CHECK(!bf.in_tmp && bf.part && !bf.hold && got == MAX_RECS * REC);
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW));
}

// Both files there: the torn temp file is never read, and the boot leaves it (on SPIFFS it may be /msgs's twin: see
// testTwoNames); the next save removes it. A failed query of /msgs can't tell whether the temp file is the only copy:
// nothing read, nothing renamed or removed.
static void testLoadBothPresent() {
  start(OLD_AND_TORN_TMP);
  boot();
  CHECK(!bf.in_tmp && !bf.hold && strcmp(ram, OLD) == 0 && holds(main_file, OLD) && holds(tmp_file, "the new l"));
  start(OLD_AND_TORN_TMP);
  faultOn(FAIL, SIZE, "/msgs");   // recovery's check of /msgs
  boot();
  CHECK(fault_used && bf.hold == HOLD_UNKNOWN && got == 0 && holds(main_file, OLD) && holds(tmp_file, "the new l"));
  clearFaults();
  CHECK(saveTouchesNothing());
  boot();
  CHECK(!bf.hold && strcmp(ram, OLD) == 0 && holds(tmp_file, "the new l"));
}

// A size query that fails at boot is not "no such file" (each start state, each query): where it decides what to read,
// nothing is read, nothing on flash changes, the session's saves fail without writing, and the next boot reads the
// complete copy. Where it doesn't (the file is there; only the temp file's query failed), the boot goes on.
static void testLoadFailedQuery() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  const char* paths[] = { "/msgs.tmp", "/msgs" };
  for (Start s : starts) {
    for (const char* p : paths) {
      start(s);
      FakeFile m = main_file, t = tmp_file;
      faultOn(FAIL, SIZE, p);
      boot();
      bool decides = (s != OLD_ONLY && s != OLD_AND_TORN_TMP) || strcmp(p, "/msgs") == 0;
      CHECK(fault_used && (bf.hold == HOLD_UNKNOWN) == decides);
      if (decides) {
        CHECK(got == 0 && same(m, main_file) && same(t, tmp_file));
        clearFaults();
        CHECK(saveTouchesNothing());
        char line[200];
        CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, "can't tell") && strstr(line, "nothing saved"));
      } else {   // /msgs read whole, and a temp file may be beside it: saved again at once
        CHECK(strcmp(ram, OLD) == 0 && holds(main_file, OLD) && bf.resave);
      }
      clearFaults();
      boot();
      const char* complete = s == TMP_ONLY ? OLDER : s == NOTHING ? "" : OLD;
      CHECK(!bf.hold && strcmp(ram, complete) == 0);
    }
  }
}

// A read that stops before the end of the file is an error, not its end: what was read is loaded, the file is kept,
// the session's saves fail without writing (a save would replace the file with less than it holds), and the next boot
// reads it again. Also from the temp file as the only copy: once renames work, the save still doesn't rename it in
// and write the shorter log over it. The end of a file is not an error.
static void testReadErrorIsNotTheEnd() {
  const Start starts[] = { OLD_ONLY, TMP_ONLY };
  for (Start s : starts) {
    for (int rf = 0; rf < 2; rf++) {
      for (int open_fails = 0; open_fails < 2; open_fails++) {
        start(s);
        bool in_tmp = s == TMP_ONLY && rf;
        if (!open_fails) faultOn(FAIL, READ, in_tmp ? "/msgs.tmp" : "/msgs");
        read_fails_open = open_fails;
        renames_fail = rf;
        const char* complete = s == TMP_ONLY ? OLDER : OLD;
        boot();
        CHECK(bf.hold == HOLD_READ && bf.in_tmp == in_tmp && !bf.resave && got < (long)strlen(complete) &&
              strncmp(ram, complete, strlen(ram)) == 0);
        CHECK(holds(in_tmp ? tmp_file : main_file, complete));
        clearFaults();   // renames work again
        CHECK(saveTouchesNothing());
        CHECK(strstr(swapFlags(bf), " held") != NULL);
        char line[200];
        CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, "read error") && strstr(line, "next boot"));
        boot();
        CHECK(!bf.hold && strcmp(ram, complete) == 0);
      }
    }
  }
  start(OLD_ONLY);   // a read that stops short without saying why: an error too, not a loss
  read_short_ok = true;
  boot();
  CHECK(bf.hold == HOLD_READ && bf.gone == GONE_NONE && got < (long)strlen(OLD) && holds(main_file, OLD));
  start(OLD_ONLY);   // shorter than what fits: read to its end, no error
  boot();
  CHECK(!bf.hold && got == (long)strlen(OLD));
}

// Repeated boots in each state, renames working or failing: after the first, nothing changes on flash and the same
// is read (a first boot finishes what a save left, or removes a temp file that isn't a copy).
static void testRepeatedBoots() {
  const Start starts[] = { OLD_ONLY, NOTHING, OLD_AND_TORN_TMP, TMP_ONLY };
  for (Start s : starts) {
    for (int rf = 0; rf < 2; rf++) {
      start(s);
      renames_fail = rf;
      boot();
      char first[MAXLEN + 1];
      snprintf(first, sizeof(first), "%s", ram);
      FakeFile m = main_file, t = tmp_file;
      for (int i = 0; i < 3; i++) {
        boot();
        CHECK(strcmp(ram, first) == 0 && same(m, main_file) && same(t, tmp_file) && !bf.hold);
      }
    }
  }
  for (int rf = 0; rf < 2; rf++) {   // and a partial temp file, the only copy
    start(NOTHING);
    putTorn(10);
    FakeFile t = tmp_file;
    renames_fail = rf;
    for (int i = 0; i < 3; i++) {
      boot();
      CHECK(bf.in_tmp && bf.part && strlen(ram) == 9 && same(t, tmp_file) && !main_file.exists);
    }
  }
}

// One failed operation or a power cut anywhere in the boot, for every start state, with renames working or not:
// nothing complete is lost, a temp file is read only when /msgs is not there, what is read is the complete copy
// unless a hold says it isn't (then the session's saves write nothing), and the next boot reads the complete copy.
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
          if (bf.in_tmp && !cut) CHECK(!main_file.exists || twins);   // a rename that failed after its first step
          if (!cut && !bf.hold) CHECK(strcmp(ram, complete ? complete : "") == 0);
          if (!cut && bf.hold) {
            CHECK(hit_kind == SIZE || hit_kind == READ);
            clearFaults();
            CHECK(saveTouchesNothing());
          }
          clearFaults();   // the next boot
          renames_fail = rf;
          boot();
          CHECK(!bf.hold && strcmp(ram, complete ? complete : "") == 0);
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
  CHECK(bf.in_tmp && strcmp(ram, OLDER) == 0 && holds(tmp_file, OLDER));
  CHECK(!swapSave(FS, bf, NEW, strlen(NEW)) && holds(tmp_file, OLDER));
  renames_fail = false;
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW));
  start(OLD_ONLY);
  faultOn(FAIL, READ, "/prefs");
  boot();
  CHECK(bf.hold == HOLD_READ);
  clearFaults();
  CHECK(saveTouchesNothing());
  base = "/msgs";
}

static void testWhole() {
  SwapFile f = fileOf("/msgs", REC, 0, MAX_RECS);
  CHECK(swapWhole(f, 0));
  CHECK(swapWhole(f, REC));
  CHECK(swapWhole(f, MAX_RECS * REC));
  CHECK(!swapWhole(f, MAX_RECS * REC + REC));   // more than a save writes
  CHECK(!swapWhole(f, REC + 1));
  CHECK(!swapWhole(f, REC - 1));
  CHECK(!swapWhole(f, FILE_ABSENT));
  CHECK(!swapWhole(f, FILE_UNKNOWN));
  SwapFile p = fileOf("/prefs", 1, 52, 60);   // store.cpp's /prefs: a v1 file or longer, up to this firmware's
  CHECK(swapWhole(p, 52) && swapWhole(p, 56) && swapWhole(p, 60) && !swapWhole(p, 51) && !swapWhole(p, 61));
  SwapFile q = fileOf("/quick", 384, 1, 1);   // store.cpp's /quick: exactly one
  CHECK(swapWhole(q, 384) && !swapWhole(q, 0) && !swapWhole(q, 383) && !swapWhole(q, 768));
  SwapFile m = fileOf("/msgs", 188, 0, 96);   // store.cpp's /msgs: up to 96 records of 188 bytes
  CHECK(swapWhole(m, 96 * 188) && !swapWhole(m, 96 * 188 + 1) && !swapWhole(m, 97 * 188));
}

// The boot line and the health line say what was read, never more: a whole /msgs has neither. The longest line fits
// store.cpp's 256 bytes.
static void testNotes() {
  char line[256];
  SwapFile f = fileOf("/msgs", REC, 0, MAX_RECS);
  f.size = 21;
  CHECK(!swapNote(f, 21, line, sizeof(line)) && strcmp(swapFlags(f), "") == 0);
  f.in_tmp = true;
  CHECK(swapNote(f, 21, line, sizeof(line)) && strstr(line, "only in /msgs.tmp") && strstr(line, "rename failed"));
  f.part = true;
  f.size = 10;
  CHECK(swapNote(f, 10, line, sizeof(line)) && strstr(line, "not a whole save") && strstr(line, "unchecked") &&
        strstr(line, "kept"));
  f.in_tmp = false;
  CHECK(swapNote(f, 10, line, sizeof(line)) && strstr(line, "not a whole save") && strstr(line, "unchecked") &&
        strcmp(swapFlags(f), " partial") == 0);
  f.part = false;
  f.hold = HOLD_READ;
  f.size = 21;
  CHECK(swapNote(f, 9, line, sizeof(line)) && strstr(line, "read error after 9 of 21 bytes") &&
        strcmp(swapFlags(f), " held") == 0);
  f.hold = HOLD_EXTRA;
  f.in_tmp = f.part = true;
  f.size = 46;
  CHECK(swapNote(f, 36, line, sizeof(line)) && strstr(line, "more than a save writes") && strstr(line, "kept"));
  SwapFile r = fileOf("/msgs", REC, 0, MAX_RECS);   // the boot finished a save that stopped before its rename
  r.size = 21;
  r.renamed = true;
  CHECK(swapNote(r, 21, line, sizeof(line)) && strstr(line, "finished a save") &&
        strstr(line, "/msgs.tmp renamed in") && strcmp(swapFlags(r), "") == 0);
  SwapFile g = fileOf("/msgs", REC, 0, MAX_RECS);   // a name whose data read as missing: kept, held
  g.size = 21;
  g.gone = GONE_PATH;
  g.hold = HOLD_READ;
  CHECK(swapNote(g, 6, line, sizeof(line)) && strstr(line, "/msgs: data read as missing after 6 of 21 bytes") &&
        strstr(line, "a power cut in a save or in the file system's page moves; may be whole on flash") &&
        strstr(line, "kept, nothing saved before the next boot, which reads it again") &&
        strcmp(swapFlags(g), " gone held") == 0);
  g.hold = HOLD_UNKNOWN;
  CHECK(swapNote(g, 0, line, sizeof(line)) && strstr(line, "after 0 of 21") && strstr(line, "can't be sized"));
  g.gone = GONE_TMP;
  g.hold = HOLD_READ;
  CHECK(swapNote(g, 6, line, sizeof(line)) && strstr(line, "/msgs.tmp: data read as missing"));
  SwapFile w = fileOf("/quick", REC, 0, MAX_RECS);   // the longest: the longest name, numbers and clauses
  w.size = 18048;
  w.gone = GONE_TMP;
  w.hold = HOLD_UNKNOWN;
  CHECK(swapNote(w, 18047, line, sizeof(line)) && strlen(line) < sizeof(line) - 1 &&
        strstr(line, "can't be sized"));
  w.gone = GONE_PATH;
  w.renamed = false;
  w.in_tmp = true;
  w.hold = HOLD_NONE;
  w.part = false;
  CHECK(swapNote(w, 18048, line, sizeof(line)) && strlen(line) < sizeof(line) - 1 && strstr(line, "saves wait"));
  g.in_tmp = g.part = true;
  CHECK(strcmp(swapFlags(g), " only-in-tmp partial gone held") == 0);
  g = fileOf("/msgs", REC, 0, MAX_RECS);   // a whole temp file read instead
  g.size = 36;
  g.gone = GONE_PATH;
  g.renamed = true;
  CHECK(swapNote(g, 36, line, sizeof(line)) && strstr(line, "/msgs.tmp, a whole save written after it, read instead "
        "and renamed in") && !strstr(line, "finished a save") && strcmp(swapFlags(g), " gone") == 0);
}

// ---- the message log over saves and boots (store.cpp's glue: msgsSave() and msgsLoad() around these functions; a
// boot that asks for it (resave) saves at once, as msgsLoad()'s msgsChanged() does within 5 s).
// Records are 4 bytes ("m001"), at most 12; the log in RAM only grows (no deletions here). Everything a boot loaded
// or a save completed with is owed: it must stay on flash until a completed save holds it. Checked at every step:
//   a completed save holds everything owed;
//   a boot without a hold loads everything owed;
//   after every boot, a boot with no faults (on a copy of the flash, once the collection relinked what it moved)
//   would load everything owed;
//   while a hold lasts, saves don't touch the flash.
// One loss is expected, and counted apart (residue): a save that deletes the data of twins (it removes the temp file
// once the log is in RAM) and is then stopped by a reset before it completes: what only RAM held is gone, and what
// is left reads as missing, so the boots hold it (stuck: the saves stop until a decision to replace it). Every other
// sequence ends with a check that saving goes on: with no faults, once a collection relinked what it moved, a boot, a
// save of one more message, a boot.

#define LREC 4
#define LMAX 12
struct Log { int n; int id[LMAX]; };
static Log lram, owed, committed;   // committed: the last completed save (what the three-session sweep measures)
static SwapFile lf;                 // the session's file: what its boot found
static int violations = 0;
static bool residue = false;        // the sequence lost what only RAM held (above)
static bool ram_reset = false;      // a reset came while the log was only in RAM (the two faults of the residue)
static bool needed_heal = false;    // the last logResumes() went on only once a collection relinked moved pages
static const char* violation = "";

static bool logHas(const Log& l, int id) {
  for (int i = 0; i < l.n; i++) {
    if (l.id[i] == id) return true;
  }
  return false;
}
static bool logHolds(const Log& big, const Log& small) {
  for (int i = 0; i < small.n; i++) {
    if (!logHas(big, small.id[i])) return false;
  }
  return true;
}
static void logUnion(Log& into, const Log& from) {
  for (int i = 0; i < from.n; i++) {
    if (!logHas(into, from.id[i]) && into.n < LMAX) into.id[into.n++] = from.id[i];
  }
}
static void flag(const char* what) {
  violations++;
  violation = what;
}
static void logFresh() {
  base = "/msgs";
  setFile(main_file, NULL);
  setFile(tmp_file, NULL);
  clearFaults();
  lram.n = owed.n = committed.n = 0;
  exposed = residue = ram_reset = false;
  violations = 0;
  violation = "";
  lf = fileOf("/msgs", LREC, 0, LMAX);
}
static void logAdd(int id) {
  if (lram.n < LMAX) lram.id[lram.n++] = id;
}
static bool logSave() {   // msgsSave()
  char buf[LMAX * LREC + 1];
  for (int i = 0; i < lram.n; i++) snprintf(buf + LREC * i, LREC + 1, "m%03d", lram.id[i]);
  int before = ops;
  bool held = lf.hold != HOLD_NONE;
  FakeFile m = main_file, t = tmp_file;
  bool ok = swapSave(FS, lf, buf, (size_t)lram.n * LREC);
  if (held && (ok || ops != before || !same(m, main_file) || !same(t, tmp_file))) flag("a held save touched the flash");
  if (ok) exposed = false;
  if (ok) {
    if (!logHolds(lram, owed)) flag("a completed save dropped a record");
    logUnion(owed, lram);
    committed = lram;
  }
  return ok;
}
static void logLoad(SwapFile& f, Log& l) {   // msgsLoad(): the whole records read
  f = fileOf("/msgs", LREC, 0, LMAX);
  char buf[LMAX * LREC];
  long n = swapLoad(FS, f, buf, sizeof(buf));
  l.n = 0;
  for (long i = 0; i + LREC <= n; i += LREC) {
    l.id[l.n++] = (buf[i + 1] - '0') * 100 + (buf[i + 2] - '0') * 10 + (buf[i + 3] - '0');
  }
}
static void logProbe(Log& pl) {   // what a boot with no faults would load, on a copy of the flash
  FakeFile m = main_file, t = tmp_file;
  bool keep_twins = twins;
  FakeFile* keep_shared = shared;
  int keep_ops = ops, keep_tsf = tmp_size_fails;
  bool keep_rf = renames_fail, keep_rfo = read_fails_open;
  Fault keep_f = fault;
  fault = NONE;
  renames_fail = read_fails_open = false;
  tmp_size_fails = 0;
  heal();   // what an interrupted page move left is on flash all the same
  SwapFile p;
  logLoad(p, pl);
  main_file = m;
  tmp_file = t;
  twins = keep_twins;
  shared = keep_shared;
  ops = keep_ops;
  tmp_size_fails = keep_tsf;
  renames_fail = keep_rf;
  read_fails_open = keep_rfo;
  fault = keep_f;
}
static void logBoot() {   // a reset with the faults armed for it; a boot cut short is followed by one more
  for (;;) {
    bool ram_only = exposed;   // the log was only in RAM: the reset lost it (counted apart: residue)
    exposed = false;
    if (ram_only) ram_reset = true;
    logLoad(lf, lram);
    bool loaded = cut_at < 0;   // the load went through (its save may not)
    Log pl;
    if (ram_only) {   // owed from here: what the flash still holds, and what was loaded
      logProbe(pl);
      if (!logHolds(pl, owed) || (loaded && !lf.hold && !logHolds(lram, owed))) residue = true;
      owed = pl;
    } else if (loaded && !lf.hold && !logHolds(lram, owed)) {
      flag("a boot without a hold lost a record");
    }
    if (loaded) logUnion(owed, lram);
    if (lf.resave && loaded) logSave();   // msgsLoad(): saved again at once
    logProbe(pl);   // a boot with no faults, on a copy of the flash, would load everything owed
    if (!exposed && !logHolds(pl, owed)) flag("the flash lost a record");   // exposed: in RAM, a save under way
    if (cut_at < 0) return;
    clearFaults();
  }
}
// No faults: a collection relinks what it moved, then a boot, a save of one more message, a boot.
static bool logResumes() {
  clearFaults();
  bool moved = main_file.relocated || tmp_file.relocated;
  heal();
  logBoot();
  logAdd(999);
  bool ok = !lf.hold && logSave();
  clearFaults();
  logBoot();
  needed_heal = moved;
  return ok && !lf.hold && lram.n == committed.n && logHolds(lram, committed);
}

// The only copy across boots: a save's rename fails (nearly full SPIFFS) after it removed /msgs; renames keep failing
// across the reboot (its save refused) and at boot; later something frees space and a save completes. Before, the
// boot showed an empty history and that save replaced it on flash with the one message since.
static void testOnlyCopyAcrossBoots() {
  logFresh();
  for (int i = 1; i <= 5; i++) logAdd(i);
  CHECK(logSave());
  logAdd(6);
  renames_fail = true;
  CHECK(!logSave());   // /msgs removed, the rename failed: /msgs.tmp = 1..6, the only copy
  CHECK(!logSave());   // the save before the reboot: refused, nothing written
  powerOn();
  logBoot();           // renames still failing
  CHECK(lf.in_tmp && !lf.hold && lram.n == 6);
  logAdd(7);
  CHECK(!logSave());   // refused while the temp file is the only copy
  renames_fail = false;
  CHECK(logSave());    // finishes the swap, then saves 1..7
  powerOn();
  logBoot();
  CHECK(lram.n == 7 && !lf.in_tmp && violations == 0);
  if (violations) printf("  A: %s\n", violation);
}

// One power cut between "remove /msgs" and the rename, and one failed rename at boot.
static void testCutBeforeRenameThenFailedBootRename() {
  logFresh();
  for (int i = 1; i <= 5; i++) logAdd(i);
  CHECK(logSave());
  logAdd(6);
  faultOn(CUT, RENAME, "/msgs.tmp");
  CHECK(!logSave());
  CHECK(fault_used && !main_file.exists && tmp_file.exists);
  clearFaults();
  renames_fail = true;   // only for the boot
  logBoot();
  CHECK(lf.in_tmp && lram.n == 6);
  renames_fail = false;
  logAdd(7);
  CHECK(logSave());
  logBoot();
  CHECK(lram.n == 7 && violations == 0);
  if (violations) printf("  A2: %s\n", violation);
}

// Two faults in one session: the temp file is the only copy; the next save's query of it fails once and the
// write it would start is cut. The save writes nothing; the boot finds the copy.
static void testFailedQueryThenCutWrite() {
  logFresh();
  for (int i = 1; i <= 5; i++) logAdd(i);
  CHECK(logSave());
  logAdd(6);
  renames_fail = true;
  CHECK(!logSave());
  faultOn(CUT, WRITE, "/msgs.tmp");
  tmp_size_fails = 1;
  torn = 2;
  logAdd(7);
  CHECK(!logSave());
  clearFaults();
  logBoot();
  CHECK(lram.n == 6 && violations == 0);
  if (violations) printf("  D: %s\n", violation);
}

// A save stopped before its rename (renames failing), the reboot's save is refused, and the boot's recovery rename
// fails too: the 11 messages are read from the temp file; once renames work, the next save holds them and the new one.
static void testHistoryKeptAfterFailedBootRecovery() {
  logFresh();
  for (int i = 1; i <= 10; i++) logAdd(i);
  CHECK(logSave());
  logAdd(11);
  renames_fail = true;
  CHECK(!logSave());
  CHECK(!logSave());
  powerOn();
  logBoot();
  CHECK(lram.n == 11 && lf.in_tmp);
  renames_fail = false;
  logAdd(12);
  CHECK(logSave());
  CHECK(main_file.exists && main_file.len == 12 * LREC && !tmp_file.exists);
  powerOn();
  logBoot();
  CHECK(lram.n == 12 && violations == 0);
}

// ---- SPIFFS's rename in two steps: /msgs and /msgs.tmp as two names of one file

struct Snap {
  FakeFile m, t;
  bool twins, exposed;
  FakeFile* shared;
  SwapFile lf;
  Log lram, owed, committed;
  int violations;
};
static Snap snap() {
  Snap x = { main_file, tmp_file, twins, exposed, shared, lf, lram, owed, committed, violations };
  return x;
}
static void restore(const Snap& x) {
  main_file = x.m;
  tmp_file = x.t;
  twins = x.twins;
  shared = x.shared;
  exposed = x.exposed;
  lf = x.lf;
  lram = x.lram;
  owed = x.owed;
  committed = x.committed;
  violations = x.violations;
  residue = false;
  clearFaults();
}
static int logSaveOps() {   // the operations a fault-free save from here takes (nothing changed)
  Snap x = snap();
  clearFaults();
  logSave();
  int n = ops;
  restore(x);
  return n;
}

// A save cut between its rename's two steps, or with that step failing, and the boot's recovery rename cut there:
// /msgs and /msgs.tmp name one file. The boot reads /msgs, changes nothing, and asks for a save at once (resave), which
// removes the temp file (deleting the data both name) with the log in RAM and writes it again. Before, the boot
// removed the temp file, the read of /msgs found no data, the saves were held, and every later boot found the same:
// the log lost, never saved again (and /prefs: onboarding at every boot).
static void testTwoNames() {
  for (int way = 0; way < 3; way++) {
    logFresh();
    for (int i = 1; i <= 5; i++) logAdd(i);
    CHECK(logSave());
    logAdd(6);
    if (way < 2) {
      int n = logSaveOps();
      faultAt(way == 0 ? CUT : FAIL, n - 1);   // the rename's second step: delete the old name
      CHECK(!logSave() && twins);
      if (way == 1) {   // a failure, no cut: the session goes on, and its next attempt completes
        clearFaults();
        CHECK(logSave() && !twins && !tmp_file.exists);
      }
    } else {   // the save stopped after removing /msgs, renames failing; the boot's rename is cut between its steps
      renames_fail = true;
      CHECK(!logSave());
      faultAt(CUT, 3);   // size, size, rename: its new name, then the old one deleted
      logLoad(lf, lram);
      CHECK(twins);
    }
    clearFaults();
    FakeFile m = main_file, t = tmp_file;
    for (int i = 0; i < 2; i++) {   // the boot changes nothing on flash, and asks for a save if there are two names
      logLoad(lf, lram);
      CHECK(lram.n == 6 && !lf.hold && lf.gone == GONE_NONE && lf.resave == (way != 1));
      CHECK(same(m, main_file) && same(t, tmp_file));
    }
    logBoot();   // msgsLoad(), and its save
    CHECK(lram.n == 6 && !twins && !tmp_file.exists && holds(main_file, "m001m002m003m004m005m006"));
    logAdd(7);
    CHECK(logSave());
    clearFaults();
    logBoot();
    CHECK(lram.n == 7 && !lf.resave && violations == 0);
    if (violations) printf("  two names (%d): %s\n", way, violation);
  }
  start(OLD_ONLY);   // the temp file can't be removed: nothing is written over it (it may be /msgs's other name; on
  setTwins(OLD);     // SPIFFS a name written over keeps the object it shares, and removing /msgs could then delete
  boot();            // the new data)
  CHECK(bf.resave);
  tmp_remove_fails = true;
  CHECK(!swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, OLD) && holds(tmp_file, OLD) && twins);
  tmp_remove_fails = false;
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW) && !tmp_file.exists);
  base = "/prefs";   // /prefs and /quick the same
  start(OLD_ONLY);
  setTwins(OLD);
  boot();
  CHECK(!bf.hold && bf.resave && strcmp(ram, OLD) == 0 && twins);
  CHECK(swapSave(FS, bf, OLD, strlen(OLD)) && holds(main_file, OLD) && !tmp_file.exists);
  base = "/msgs";
  const Start no_tmp[] = { OLD_ONLY, NOTHING };   // no temp file beside it: no save asked for
  for (Start st : no_tmp) {
    start(st);
    boot();
    CHECK(!bf.resave);
  }
  start(OLD_ONLY);   // ... nor when /msgs wasn't read whole (a save would write less than it holds)
  setFile(tmp_file, "the new l");
  faultOn(FAIL, READ, "/msgs");
  boot();
  CHECK(bf.hold == HOLD_READ && !bf.resave);
  start(OLD_ONLY);
  setFile(main_file, "the new l+");   // not a whole save: its whole records read, unchecked
  setFile(tmp_file, "the new l");
  boot();
  CHECK(bf.part && !bf.resave);
}

// Two names of the log left by a rename cut, and the collection run by other files' writes before any save of the
// log: it moves the pages they share and rewrites one name's index, so the other reads as missing. The boot that
// saves at once ends the two names before that (resave); and a boot that finds them split reads the whole name, the
// temp file in place before /msgs is removed (removing a stale /msgs deletes the data both name), and saves it again.
static void testTwoNamesSplitByCollection() {
  const char* LOG6 = "m001m002m003m004m005m006";
  for (int stale = 0; stale < 2; stale++) {
    logFresh();
    for (int i = 1; i <= 5; i++) logAdd(i);
    CHECK(logSave());
    logAdd(6);
    faultAt(CUT, logSaveOps() - 1);
    CHECK(!logSave() && twins);
    clearFaults();
    split(stale ? tmp_file : main_file, 5);   // before the first boot
    Snap x = snap();
    logLoad(lf, lram);
    CHECK(lram.n == 6 && !lf.hold && lf.resave);
    if (!stale) CHECK(lf.gone == GONE_PATH && lf.renamed && main_file.readable == 0 && exposed);   // in RAM only now
    restore(x);
    logBoot();
    CHECK(lram.n == 6 && holds(main_file, LOG6) && !tmp_file.exists && violations == 0);
    CHECK(logResumes() && violations == 0);
  }
  logFresh();   // the boot that found the two names saves them away; boots and other files' writes after it
  for (int i = 1; i <= 5; i++) logAdd(i);
  CHECK(logSave());
  logAdd(6);
  faultAt(CUT, logSaveOps() - 1);
  CHECK(!logSave() && twins);
  clearFaults();
  logBoot();
  CHECK(!twins && holds(main_file, LOG6));
  for (int i = 0; i < 3; i++) {
    split(main_file, 5);   // nothing to split now
    logBoot();
    CHECK(lram.n == 6 && !lf.hold && holds(main_file, LOG6));
  }
  CHECK(violations == 0);
}

// The save that writes a two-names file again, stopped at each step by a second power cut: until it completes the
// log is only in RAM, and what is left on flash may read as missing (both faults needed: the residue). Such a file is
// held, not replaced: the saves stop until a decision to replace it, and the boot line and the "!" say so. Where the
// cut left a whole temp file, or nothing missing, saving goes on.
static void testSecondCutInTheRewrite() {
  const int torns[] = { -1, 0, 2, 9 };
  logFresh();
  for (int i = 1; i <= 5; i++) logAdd(i);
  CHECK(logSave());
  logAdd(6);
  faultAt(CUT, logSaveOps() - 1);
  CHECK(!logSave() && twins);
  clearFaults();
  logLoad(lf, lram);   // the boot, before its save
  CHECK(lram.n == 6 && !lf.hold && lf.resave);
  logAdd(7);
  Snap x = snap();
  int n = logSaveOps();
  int lost = 0, kept = 0;
  for (int k = 0; k <= n; k++) {
    for (int t : torns) {
      restore(x);
      faultAt(CUT, k);
      torn = t;
      bool ok = logSave();
      logBoot();
      if (lram.n < 6) {
        lost++;
        CHECK(residue && lf.hold && lf.gone != GONE_NONE);
        char line[300];
        CHECK(swapNote(lf, (long)lram.n * LREC, line, sizeof(line)) && strstr(line, "read as missing") &&
              strstr(line, "nothing saved before the next boot"));
        Snap y = snap();
        clearFaults();
        logAdd(8);
        CHECK(!logSave() && ops == 0);   // held: nothing written over what is left
        restore(y);
        CHECK(!logResumes());   // for good: what was only in RAM is gone, and what is left reads as missing
      } else {
        kept++;
        if (ok) CHECK(lram.n == 7);
        CHECK(logResumes());
      }
      CHECK(violations == 0);
    }
  }
  CHECK(lost > 0 && kept > 0);   // the window is there (the model says so too)
}

// A name listed whose data read as missing may be whole on flash (the collection's page move cut part-way): it is
// kept and held, its whole records before the gap read, nothing removed or written; a later collection relinks it and
// the boot after that reads it whole. Only a temp file that is a whole save, not empty, is read instead (in place,
// then /msgs removed and it renamed in, and saved again at once). The boot line and the health line say so.
static void testMissingIsHeld() {
  char line[300];
  for (int off = 0; off <= 7; off += 7) {   // /msgs reading as missing from byte 0, or 7: kept, held
    start(OLD_ONLY);
    relocate(main_file, (size_t)off);
    FakeFile m = main_file;
    boot();
    CHECK(bf.hold == HOLD_READ && bf.gone == GONE_PATH && got == off / REC * REC && same(m, main_file));
    CHECK(strncmp(ram, OLD, (size_t)got) == 0 && !bf.resave);
    CHECK(strcmp(swapFlags(bf), " gone held") == 0);   // 2 whole records, or none: whole saves of their own
    CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, "/msgs: data read as missing") &&
          strstr(line, "page moves") && strstr(line, "kept, nothing saved before the next boot"));
    clearFaults();
    CHECK(saveTouchesNothing());
    boot();   // the same until a collection relinks it
    CHECK(bf.hold == HOLD_READ && same(m, main_file));
    heal();
    boot();
    CHECK(!bf.hold && bf.gone == GONE_NONE && strcmp(ram, OLD) == 0);
  }
  for (int off = 0; off <= 7; off += 7) {   // " partial" says what was read, not the size listed: 22 bytes listed,
    start(OLD_ONLY);                         // missing from byte 0 or 7 (0 or 2 whole records read: whole saves)
    setFile(main_file, "the old log, complete+");
    relocate(main_file, (size_t)off);
    boot();
    CHECK(bf.hold == HOLD_READ && got == off / REC * REC && strcmp(swapFlags(bf), " gone held") == 0);
  }
  const char* partial_tmps[] = { "", "the new l+", "t" };   // a temp file that isn't a whole save, or is empty
  for (const char* pt : partial_tmps) {
    start(OLD_ONLY);
    relocate(main_file, 0);
    setFile(tmp_file, pt);
    FakeFile m = main_file, t = tmp_file;
    boot();
    CHECK(bf.hold == HOLD_READ && got == 0 && same(m, main_file) && same(t, tmp_file) && !bf.in_tmp);
    heal();
    boot();
    CHECK(!bf.hold && strcmp(ram, OLD) == 0 && bf.resave);
  }
  start(OLD_ONLY);   // the temp file's query fails: it may be the copy, both kept
  relocate(main_file, 0);
  setFile(tmp_file, NEW);
  tmp_size_fails = 1;
  boot();
  CHECK(bf.hold == HOLD_UNKNOWN && bf.gone == GONE_PATH && holds(tmp_file, NEW) && main_file.exists);
  CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, "read as missing") && strstr(line, "can't be sized"));
  clearFaults();
  CHECK(saveTouchesNothing());
  start(OLD_ONLY);   // a whole temp file, not empty, written after it: read in place, /msgs removed, renamed in
  main_file.readable = 0;   // (on SPIFFS: a save's that had removed /msgs's other name, then was cut)
  setFile(tmp_file, NEW);
  boot();
  CHECK(!bf.hold && bf.gone == GONE_PATH && bf.renamed && bf.resave && strcmp(ram, NEW) == 0);
  CHECK(holds(main_file, NEW) && !tmp_file.exists);
  CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, "read as missing") &&
        strstr(line, "/msgs.tmp, a whole save written after it, read instead and renamed in"));
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW) && strcmp(swapFlags(bf), "") == 0);
  start(OLD_ONLY);   // ... its rename failing: read there, the save renames it in
  main_file.readable = 0;
  setFile(tmp_file, NEW);
  renames_fail = true;
  boot();
  CHECK(!bf.hold && bf.in_tmp && !main_file.exists && holds(tmp_file, NEW) && strcmp(ram, NEW) == 0);
  clearFaults();
  CHECK(swapSave(FS, bf, NEW, strlen(NEW)) && holds(main_file, NEW) && !tmp_file.exists);
  for (int way = 0; way < 3; way++) {   // ... /msgs can't be removed, or the temp file can't be read whole: held, both
    start(OLD_ONLY);                     // kept, what was read of /msgs in RAM (not the temp file, which a boot that
    relocate(main_file, 7);              // reads /msgs whole drops, as any save that stopped)
    setFile(tmp_file, NEW);
    if (way == 0) faultOn(FAIL, REMOVE, "/msgs");
    if (way == 1) faultOn(FAIL, READ, "/msgs.tmp");
    if (way == 2) tmp_file.readable = 6;
    FakeFile m = main_file, t = tmp_file;
    boot();
    CHECK(bf.hold == HOLD_READ && bf.gone == GONE_PATH && !bf.in_tmp && !bf.resave && got == 6);
    CHECK(strncmp(ram, OLD, 6) == 0 && same(m, main_file) && same(t, tmp_file));
    CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, "/msgs: data read as missing after 6 of 21"));
    clearFaults();
    CHECK(saveTouchesNothing());
  }
  for (int rf = 0; rf < 2; rf++) {   // the temp file, the only copy, reading as missing (renames failing or not)
    start(TMP_ONLY);
    relocate(tmp_file, 4);
    renames_fail = rf;
    boot();
    CHECK(bf.hold == HOLD_READ && bf.gone == (rf ? GONE_TMP : GONE_PATH) && bf.in_tmp == rf && !bf.renamed);
    CHECK(got == 3 && !bf.resave && (rf ? tmp_file.exists && !main_file.exists : main_file.exists && !tmp_file.exists));
    CHECK(strcmp(swapFlags(bf), rf ? " only-in-tmp gone held" : " gone held") == 0);
    CHECK(swapNote(bf, got, line, sizeof(line)) && strstr(line, rf ? "/msgs.tmp: data read as missing" :
                                                                     "/msgs: data read as missing"));
    clearFaults();
    CHECK(saveTouchesNothing());
    heal();
    boot();
    CHECK(!bf.hold && strcmp(ram, OLDER) == 0);
  }
  base = "/prefs";   // /prefs the same: never its defaults saved over it
  start(OLD_ONLY);
  relocate(main_file, 0);
  boot();
  CHECK(bf.hold == HOLD_READ && got == 0);
  clearFaults();
  CHECK(saveTouchesNothing());
  base = "/msgs";
}

// The collection running inside a save's write (the partition in its steady state), cut while it moved a page of
// /msgs: /msgs reads as missing from that page with its data whole on flash, and the temp file is 0 bytes or cut.
// The boot holds (nothing removed, nothing renamed over it) until a collection relinks it; then saving goes on.
// Before, the boot removed /msgs, or renamed the empty temp file over it, or kept the records before the page and
// saved over the rest.
static void testInterruptedPageMove() {
  for (int off = 0; off <= 6; off += 3) {
    for (int t = 0; t <= 2; t += 2) {
      logFresh();
      for (int i = 1; i <= 5; i++) logAdd(i);
      CHECK(logSave());
      logBoot();
      logAdd(6);
      faultOn(CUT, WRITE, "/msgs.tmp");
      torn = t;
      gc_off = off;
      CHECK(!logSave() && main_file.relocated);
      logBoot();
      CHECK(lf.hold == HOLD_READ && lf.gone == GONE_PATH && lram.n == off / LREC && main_file.exists);
      logAdd(7);
      CHECK(!logSave());   // held: touches nothing (logSave checks)
      logBoot();
      CHECK(lf.hold && violations == 0);
      CHECK(logResumes() && needed_heal && violations == 0);
      if (violations) printf("  page move (%d, %d): %s\n", off, t, violation);
    }
  }
}

// One fault for a save or a boot: none; a power cut at operation k (a write cut keeps 2 bytes); operation k failing;
// or every rename failing. A save also: a power cut in its temp file's write while the collection moved a page of
// /msgs (at byte 0, the write leaving 0 bytes; at byte 5, 2 bytes). A boot instead: before it, another file's save
// was cut while the collection moved a page of /msgs (at 0, at 5) or /msgs.tmp (at 5); a completed collection split
// two names of the log (/msgs or /msgs.tmp reading as missing from byte 5); or one relinked what an earlier one moved.
#define SAVE_OPS 10
#ifndef BOOT_OPS
#define BOOT_OPS 15   // the boot's own operations and its save (resave)
#endif
#ifndef SAVE_MORE
#define SAVE_MORE 2
#endif
#ifndef BOOT_MORE
#define BOOT_MORE 6
#endif
#define SAVE_CHOICES (2 * SAVE_OPS + 2 + SAVE_MORE)
#define BOOT_CHOICES (2 * BOOT_OPS + 2 + BOOT_MORE)
static void arm(int choice, int nops) {
  clearFaults();
  if (choice == 0) return;
  if (choice <= nops) {
    faultAt(CUT, choice - 1);
    torn = 2;
  } else if (choice <= 2 * nops) {
    faultAt(FAIL, choice - 1 - nops);
  } else if (choice == 2 * nops + 1) {
    renames_fail = true;
  } else if (nops == SAVE_OPS) {
    int x = choice - 2 * nops - 2;
    faultOn(CUT, WRITE, "/msgs.tmp");
    torn = x == 0 ? 0 : 2;
    gc_off = x == 0 ? 0 : 5;
  } else {
    switch (choice - 2 * nops - 2) {
      case 0: relocate(main_file, 0); break;
      case 1: relocate(main_file, 5); break;
      case 2: relocate(tmp_file, 5); break;
      case 3: split(main_file, 5); break;
      case 4: split(tmp_file, 5); break;
      default: heal(); break;
    }
  }
}
static void logStart(int s) {   // 0: nothing saved yet; 1: a completed save of three messages, booted
  logFresh();
  if (s == 0) return;
  for (int i = 1; i <= 3; i++) logAdd(i);
  logSave();
  logBoot();
}
static int next_id;

// Every fault sequence of SWEEP_SESSIONS sessions (each: a message, a save, a boot, each with one fault of the
// choices above), from both start states. 2 sessions run here (1,663,488 sequences); 3 (about 1.5 billion) only by
// hand: -DSWEEP_SESSIONS=3. -DSAVE_MORE=0 -DBOOT_MORE=0 -DBOOT_OPS=7 leaves out the collection (the earlier sweep's
// shape, with the boot's save cut only in its first operations).
#ifndef SWEEP_SESSIONS
#define SWEEP_SESSIONS 2
#endif
static void testExhaustiveSweep() {
  long total = 0, bad = 0, res = 0, stuck = 0, wedged = 0, healed = 0;
  const char* first = NULL;
  long combos = 1;
  for (int s = 0; s < SWEEP_SESSIONS; s++) combos *= (long)SAVE_CHOICES * BOOT_CHOICES;
  for (int st = 0; st < 2; st++) {
    for (long c = 0; c < combos; c++) {
      logStart(st);
      next_id = 10;
      long x = c;
      for (int s = 0; s < SWEEP_SESSIONS; s++) {
        int sc = (int)(x % SAVE_CHOICES);
        x /= SAVE_CHOICES;
        int bc = (int)(x % BOOT_CHOICES);
        x /= BOOT_CHOICES;
        logAdd(next_id++);
        arm(sc, SAVE_OPS);
        logSave();
        arm(bc, BOOT_OPS);
        logBoot();
      }
      bool resumes = logResumes();
      total++;
      if (violations) {
        bad++;
        if (!first) first = violation;
      } else {
        res += residue;
        if (!resumes && ram_reset) stuck++;
        else if (!resumes) wedged++;
        else healed += needed_heal;
      }
    }
  }
  printf("  sweep: %ld of %ld fault sequences (%d sessions) break an invariant%s%s; %ld lose what only RAM held "
         "(two faults: a rename cut part-way, then the save that writes the file again stopped); %ld stop saving after "
         "a reset while the log was only in RAM (those two faults; held for good); %ld others stop saving; %ld resume "
         "once a collection relinks moved pages\n",
         bad, total, SWEEP_SESSIONS, first ? ": " : "", first ? first : "", res, stuck, wedged, healed);
  CHECK(bad == 0 && wedged == 0);
}

// Seeded: longer runs, several saves per session, renames failing for a while across saves and boots, and failed
// size queries of the temp file on top of the faults above.
static uint32_t rng = 0x9e3779b9u;
static uint32_t rnd(uint32_t n) {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng % n;
}
static void testSeededSweep() {
  long total = 0, bad = 0, res = 0, stuck = 0, wedged = 0, healed = 0;
  const char* first = NULL;
  for (int run = 0; run < 20000; run++) {
    logStart((int)rnd(2));
    next_id = 10;
    bool lasting = false;
    int sessions = 3 + (int)rnd(4);
    for (int s = 0; s < sessions; s++) {
      if (rnd(4) == 0) lasting = !lasting;   // renames start or stop failing, for a while
      int saves = 1 + (int)rnd(3);
      for (int i = 0; i < saves; i++) {
        logAdd(next_id++);
        arm((int)rnd(SAVE_CHOICES), SAVE_OPS);
        if (lasting) renames_fail = true;
        if (rnd(8) == 0) tmp_size_fails = 1;
        logSave();
        if (cut_at >= 0) break;   // the power went: the boot is next
      }
      arm((int)rnd(BOOT_CHOICES), BOOT_OPS);
      if (lasting) renames_fail = true;
      if (rnd(8) == 0) tmp_size_fails = 1;
      logBoot();
    }
    bool resumes = logResumes();
    total++;
    if (violations) {
      bad++;
      if (!first) first = violation;
    } else {
      res += residue;
      if (!resumes && ram_reset) stuck++;
      else if (!resumes) wedged++;
      else healed += needed_heal;
    }
  }
  printf("  seeded: %ld of %ld runs break an invariant%s%s; %ld lose what only RAM held; %ld stop saving after a "
         "reset while the log was only in RAM; %ld others stop saving; %ld resume once a collection relinks moved "
         "pages\n", bad, total, first ? ": " : "", first ? first : "", res, stuck, wedged, healed);
  CHECK(bad == 0 && wedged == 0);
}

// An earlier exhaustive probe, as it was: three sessions, each a message and a save with no fault, a cut at operation
// 0..5 (2 bytes kept) or renames failing, then a boot with renames working or failing; a sequence breaks when a boot
// loads less than the last completed save. Before: 316 of 4096 broke (main: 608).
static void testThreeSessionSweep() {
  int bad = 0, total = 0;
  atomic_rename = true;   // as that probe modelled it
  for (int a = 0; a < 8; a++) {
    for (int b = 0; b < 8; b++) {
      for (int c = 0; c < 8; c++) {
        for (int boots = 0; boots < 8; boots++) {
          logFresh();
          int choice[3] = { a, b, c };
          bool broke = false;
          for (int s = 0; s < 3; s++) {
            logAdd(s + 1);
            clearFaults();
            if (choice[s] >= 1 && choice[s] <= 6) {
              faultAt(CUT, choice[s] - 1);
              torn = 2;
            }
            renames_fail = choice[s] == 7;
            logSave();
            clearFaults();
            renames_fail = (boots >> s) & 1;
            logLoad(lf, lram);
            if (lf.hold || !logHolds(lram, committed)) broke = true;
          }
          total++;
          bad += broke;
        }
      }
    }
  }
  atomic_rename = false;
  printf("  three-session sweep: %d of %d fault sequences lose a completed save at some boot\n", bad, total);
  CHECK(bad == 0);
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
  testFailedQueryKeepsTheOnlyCopy();
  testLoadWhatRecoveryLeaves();
  testLoadWhenRenameKeepsFailing();
  testPartialTmpIsNeverRenamedIn();
  testOversizedOnlyCopyIsKept();
  testLoadBothPresent();
  testLoadFailedQuery();
  testReadErrorIsNotTheEnd();
  testRepeatedBoots();
  testLoadFaultAnywhere();
  testLoadOtherFile();
  testWhole();
  testNotes();
  testOnlyCopyAcrossBoots();
  testCutBeforeRenameThenFailedBootRename();
  testFailedQueryThenCutWrite();
  testHistoryKeptAfterFailedBootRecovery();
  testTwoNames();
  testTwoNamesSplitByCollection();
  testSecondCutInTheRewrite();
  testMissingIsHeld();
  testInterruptedPageMove();
  testThreeSessionSweep();
  testExhaustiveSweep();
  testSeededSweep();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
