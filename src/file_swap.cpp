#include <stdarg.h>
#include <stdio.h>
#include "file_swap.h"

static void tmpName(char* tmp, size_t size, const char* path) { snprintf(tmp, size, "%s.tmp", path); }

bool swapWhole(const SwapFile& f, long size) {
  return size >= 0 && (size_t)size % f.rec == 0 && (size_t)size / f.rec >= f.min && (size_t)size / f.rec <= f.max;
}

// Reads name, which the file system says is size bytes, into dst (at most cap). Sets size and part, and a hold when the
// read stops before the end for any reason but "its data are not there" (*gone: the caller decides).
static long readIn(const FileOps& fs, SwapFile& f, const char* name, long size, void* dst, size_t cap, bool* gone) {
  f.size = size;
  f.part = !swapWhole(f, size);
  *gone = false;
  size_t want = (size_t)size < cap ? (size_t)size : cap;
  uint8_t how = READ_OK;
  long got = want ? fs.read(name, dst, want, &how) : 0;
  if (got == (long)want) {
    if (f.in_tmp && (size_t)size > cap) f.hold = HOLD_EXTRA;   // the only copy holds more than was read
    return got;
  }
  if (got < 0 || got > (long)want) {
    got = 0;
    how = READ_FAILED;
  }
  if (how == READ_GONE) *gone = true;
  else f.hold = HOLD_READ;   // the file system said how long it is: stopping before that is an error, not its end
  return got;
}

// The name is listed but its data read as missing from got bytes on (READ_GONE). Not lost for sure: SPIFFS's garbage
// collection moves a live page and deletes the original before it rewrites the file's index, so a power cut in
// between reads the same way, with the data whole on flash (file_swap.h). What is returned is its whole records.
static long goneAt(SwapFile& f, uint8_t which, long got) {
  f.gone = which;
  got -= got % (long)f.rec;
  f.part = !swapWhole(f, got);
  return got;
}

long swapLoad(const FileOps& fs, SwapFile& f, void* dst, size_t cap) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), f.path);
  f.in_tmp = f.part = f.renamed = f.resave = false;
  f.gone = GONE_NONE;
  f.hold = HOLD_NONE;
  f.size = FILE_ABSENT;
  long t = fs.size(tmp), m = fs.size(f.path);
  bool gone;
  if (m >= 0) {
    // A temp file beside path is left for the save that follows, which removes it once the file is in RAM: a save that
    // stopped before removing path left it, or a rename cut part-way left it as path's other name (removing it deletes
    // path's data). path read whole: that save is asked for now, before other files' writes split the two names.
    long got = readIn(fs, f, f.path, m, dst, cap, &gone);
    if (!gone) {
      f.resave = t != FILE_ABSENT && !f.hold && !f.part;
      return got;
    }
    got = goneAt(f, GONE_PATH, got);
    if (!(t > 0 && swapWhole(f, t))) {   // no whole save after it: path may be whole on flash, keep it, write nothing
      f.hold = t == FILE_UNKNOWN ? HOLD_UNKNOWN : HOLD_READ;
      return got;
    }
    // A whole save written after path: read in place first (if the two are one file's names, split by the garbage
    // collection, removing path deletes the data they share), then path removed and the temp file renamed in.
    f.in_tmp = true;
    long n = readIn(fs, f, tmp, t, dst, cap, &gone);
    if (!gone && !f.hold && fs.remove(f.path)) {
      f.resave = true;   // the file is in RAM; on flash too, unless path was its other name
      if (fs.rename(tmp, f.path)) {
        f.in_tmp = false;
        f.renamed = true;
      }
      return n;
    }
    // The temp file isn't all there either, or path can't be removed: keep both, write nothing, and hold what was read
    // of path (once it reads whole, a boot reads path and a save drops the temp file, as for any save that stopped).
    f.in_tmp = false;
    got = readIn(fs, f, f.path, m, dst, cap, &gone);
    f.hold = HOLD_READ;
    return gone ? goneAt(f, GONE_PATH, got) : got;
  } else if (t == FILE_ABSENT && m == FILE_ABSENT) {
    return 0;                                // nothing saved yet
  } else if (t == FILE_UNKNOWN || m == FILE_UNKNOWN) {
    f.hold = HOLD_UNKNOWN;                   // the temp file may be the only copy, or path may be there: can't tell
    f.size = FILE_UNKNOWN;                   // which to read, so read nothing and write nothing
    return 0;
  }
  // path is gone, the temp file is there: the only copy
  const char* name = tmp;
  if (swapWhole(f, t) && fs.rename(tmp, f.path)) {   // not a whole save: never renamed in as one
    name = f.path;
    f.renamed = true;
  } else {
    f.in_tmp = true;
    f.resave = swapWhole(f, t);   // its rename failed: if after its first step, path is its other name now
  }
  long got = readIn(fs, f, name, t, dst, cap, &gone);
  if (!gone) {
    if (f.hold) f.resave = false;
    return got;
  }
  f.renamed = f.resave = false;
  f.hold = HOLD_READ;   // may be whole on flash: keep it, write nothing
  return goneAt(f, name == tmp ? GONE_TMP : GONE_PATH, got);
}

bool swapRecover(const FileOps& fs, SwapFile& f) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), f.path);
  long t = fs.size(tmp);
  if (t == FILE_ABSENT) return true;
  long m = fs.size(f.path);
  // path is there: the temp file is a save's that stopped before removing path, or path's other name (a rename cut
  // part-way), and removing it deletes the data both name. A save runs only with the file in RAM (no hold), and writes
  // it all again. A temp file that can't be removed is not written over: it may be path's other name.
  if (m >= 0) return fs.remove(tmp);
  if (t == FILE_UNKNOWN || m == FILE_UNKNOWN) return false;   // the temp file may be the only copy
  // path is gone: the temp file is the only copy. It is renamed in when it is a whole save, or, when it isn't, only if
  // the boot read it to its end and nothing held the saves: the save that follows holds what was read from it.
  bool read_all = f.in_tmp && f.hold == HOLD_NONE && t == f.size;
  if (!swapWhole(f, t) && !read_all) return false;
  if (!fs.rename(tmp, f.path)) return false;
  f.in_tmp = false;
  return true;
}

bool swapSave(const FileOps& fs, SwapFile& f, const void* src, size_t len) {
  if (f.hold) return false;   // the flash holds, or may hold, more than this session read: never write over it
  if (!swapRecover(fs, f)) return false;   // a copy that may be the only one is still in the temp file
  char tmp[32];
  tmpName(tmp, sizeof(tmp), f.path);
  if (!fs.write(tmp, src, len) || fs.size(tmp) != (long)len) {   // e.g. flash full: keep the old file
    fs.remove(tmp);
    return false;
  }
  fs.remove(f.path);
  if (!fs.rename(tmp, f.path)) return false;
  f.in_tmp = f.part = f.renamed = f.resave = false;
  f.gone = GONE_NONE;
  return true;
}

const char* swapFlags(const SwapFile& f) {
  static const char* const FLAGS[16] = {
    "",           " only-in-tmp",           " partial",           " only-in-tmp partial",
    " gone",      " only-in-tmp gone",      " partial gone",      " only-in-tmp partial gone",
    " held",      " only-in-tmp held",      " partial held",      " only-in-tmp partial held",
    " gone held", " only-in-tmp gone held", " partial gone held", " only-in-tmp partial gone held",
  };
  return FLAGS[(f.in_tmp ? 1 : 0) | (f.part ? 2 : 0) | (f.gone ? 4 : 0) | (f.hold ? 8 : 0)];
}

static void add(char* line, size_t size, size_t* n, const char* fmt, ...) {   // one more clause, after "; "
  if (*n && *n + 2 < size) {
    line[(*n)++] = ';';
    line[(*n)++] = ' ';
    line[*n] = 0;
  }
  if (*n + 1 >= size) return;
  va_list ap;
  va_start(ap, fmt);
  int r = vsnprintf(line + *n, size - *n, fmt, ap);
  va_end(ap);
  if (r > 0) *n += (size_t)r < size - *n ? (size_t)r : size - 1 - *n;
}

// Why a name's data can read as missing (file_swap.h): the boot line says both causes.
static const char* const MISSING = "a power cut in a save or in the file system's page moves; may be whole on flash";

bool swapNote(const SwapFile& f, long got, char* line, size_t size) {
  const char* p = f.path;
  const char* t = f.in_tmp ? ".tmp" : "";
  size_t n = 0;
  line[0] = 0;
  bool took = f.gone == GONE_PATH && (f.renamed || f.in_tmp);   // path read as missing, a whole temp file read instead
  if (f.gone && !took) {
    add(line, size, &n, "%s%s: data read as missing after %ld of %ld bytes (%s): kept, nothing saved before the next "
        "boot, which reads it again%s", p, f.gone == GONE_TMP ? ".tmp" : "", got, f.size, MISSING,
        f.hold == HOLD_UNKNOWN ? "; its temp file can't be sized" : "");
    return true;
  }
  if (took) {
    add(line, size, &n, "%s: data read as missing (%s); %s.tmp, a whole save written after it, read instead%s", p,
        MISSING, p, f.renamed ? " and renamed in" : " (its rename failed: saves wait until it renames)");
    return true;   // no hold: the temp file was read whole and path removed
  }
  if (f.renamed) add(line, size, &n, "%s: finished a save that stopped before its rename (%s.tmp renamed in)", p, p);
  if (f.hold == HOLD_UNKNOWN) {
    add(line, size, &n, "%s: can't tell what is on flash (a size query failed): nothing read, nothing saved before "
        "the next boot", p);
  } else if (f.hold == HOLD_READ) {
    add(line, size, &n, "%s%s: read error after %ld of %ld bytes: not saved before the next boot, which reads it "
        "again", p, t, got, f.size);
  } else if (f.hold == HOLD_EXTRA) {
    add(line, size, &n, "%s: only in %s.tmp, %ld bytes, more than a save writes: the first %ld read, unchecked; kept, "
        "nothing saved before the next boot", p, p, f.size, got);
  } else if (f.in_tmp && !f.part) {
    add(line, size, &n, "%s: only in %s.tmp (its rename failed): read there; saves wait until it renames", p, p);
  } else if (f.in_tmp) {
    add(line, size, &n, "%s: only in %s.tmp, %ld bytes, not a whole save (cut, or not ours): read, unchecked; kept "
        "until a save holds it", p, p, f.size);
  } else if (f.part) {
    add(line, size, &n, "%s: %ld bytes, not a whole save: %ld read, unchecked", p, f.size, got);
  }
  return n > 0;
}
