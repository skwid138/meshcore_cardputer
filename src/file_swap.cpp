#include <stdarg.h>
#include <stdio.h>
#include "file_swap.h"

static void tmpName(char* tmp, size_t size, const char* path) { snprintf(tmp, size, "%s.tmp", path); }

bool swapWhole(const SwapFile& f, long size) {
  return size >= 0 && (size_t)size % f.rec == 0 && (size_t)size / f.rec >= f.min && (size_t)size / f.rec <= f.max;
}

// Reads name, which the file system says is size bytes, into dst (at most cap). Sets size and part, and a hold when the
// read stops before the end for any reason but "its data are not there" (*gone).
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

// The name is listed but its data are gone (its other name was removed, or a save writing it again was stopped): lost,
// not uncertain. What was read before the gap is all there is: its whole records.
static long lost(SwapFile& f, uint8_t which, long got) {
  f.gone = which;
  got -= got % (long)f.rec;
  f.part = !swapWhole(f, got);
  return got;
}

long swapLoad(const FileOps& fs, SwapFile& f, void* dst, size_t cap) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), f.path);
  f.in_tmp = f.part = f.renamed = false;
  f.gone = GONE_NONE;
  f.hold = HOLD_NONE;
  f.size = FILE_ABSENT;
  long t = fs.size(tmp), m = fs.size(f.path);
  bool gone;
  if (m >= 0) {
    // A temp file beside path is left for the next save, which removes it once the file is in RAM: a save that stopped
    // before removing path left it, or a rename cut part-way left it as path's other name (removing it deletes path's
    // data).
    long got = readIn(fs, f, f.path, m, dst, cap, &gone);
    if (!gone) return got;
    // path's data are gone. Its records read are kept on flash with it until a save replaces it (a save removes path
    // anyway); a temp file beside it was written after the loss, from RAM that held path, and is read instead when it
    // is a whole save, or when nothing of path was read.
    got = lost(f, GONE_PATH, got);
    if (t == FILE_UNKNOWN) {   // it may be that temp file: write nothing
      f.hold = HOLD_UNKNOWN;
      return got;
    }
    if (t == FILE_ABSENT || (got > 0 && !swapWhole(f, t))) {
      if (got == 0) fs.remove(f.path);   // nothing of it kept: the name goes (a save would remove it anyway)
      return got;
    }
    if (!fs.remove(f.path)) {   // the temp file can't be renamed in, and may be the copy: write nothing
      f.hold = HOLD_READ;
      return got;
    }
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
  }
  long got = readIn(fs, f, name, t, dst, cap, &gone);
  if (!gone) return got;
  f.renamed = false;
  got = lost(f, name == tmp ? GONE_TMP : GONE_PATH, got);
  if (got == 0 && fs.remove(name)) f.in_tmp = false;   // nothing of it kept: the name goes; else kept until a save
  return got;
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
  // the boot read all there is of it (to its end, or to where its data stop) and nothing held the saves: the save that
  // follows holds what was read from it.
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
  f.in_tmp = f.part = f.renamed = false;
  f.gone = GONE_NONE;
  return true;
}

const char* swapFlags(const SwapFile& f) {
  static const char* const FLAGS[16] = {
    "",           " only-in-tmp",           " partial",           " only-in-tmp partial",
    " lost",      " only-in-tmp lost",      " partial lost",      " only-in-tmp partial lost",
    " held",      " only-in-tmp held",      " partial held",      " only-in-tmp partial held",
    " lost held", " only-in-tmp lost held", " partial lost held", " only-in-tmp partial lost held",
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

bool swapNote(const SwapFile& f, long got, char* line, size_t size) {
  const char* p = f.path;
  const char* t = f.in_tmp ? ".tmp" : "";
  size_t n = 0;
  line[0] = 0;
  bool then_tmp = f.gone == GONE_PATH && (f.renamed || f.in_tmp);   // path's data gone, the temp file read instead
  if (f.gone && !then_tmp) {
    const char* g = f.gone == GONE_TMP ? ".tmp" : "";
    if (f.hold == HOLD_UNKNOWN) {
      add(line, size, &n, "%s%s: its data were gone on flash (a save was stopped), and %s.tmp can't be sized: %ld of "
          "%ld bytes read, nothing saved before the next boot", p, g, p, got, f.size);
    } else if (f.hold) {
      add(line, size, &n, "%s%s: its data were gone on flash (a save was stopped), and it can't be removed to rename "
          "%s.tmp in: nothing saved before the next boot", p, g, p);
    } else if (got > 0) {
      add(line, size, &n, "%s%s: its data were gone on flash (a save was stopped): %ld of %ld bytes kept, whole "
          "records, until a save replaces it", p, g, got, f.size);
    } else {
      add(line, size, &n, "%s%s: its data were gone on flash (a save was stopped): nothing of it kept", p, g);
    }
    return true;
  }
  if (then_tmp) add(line, size, &n, "%s: its data were gone on flash (a save was stopped): the name removed", p);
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
