#include <stdio.h>
#include "file_swap.h"

static void tmpName(char* tmp, size_t size, const char* path) { snprintf(tmp, size, "%s.tmp", path); }

bool swapWhole(const SwapFile& f, long size) {
  return size >= 0 && (size_t)size % f.rec == 0 && (size_t)size / f.rec >= f.min && (size_t)size / f.rec <= f.max;
}

long swapLoad(const FileOps& fs, SwapFile& f, void* dst, size_t cap) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), f.path);
  f.in_tmp = f.part = false;
  f.hold = HOLD_NONE;
  f.size = FILE_ABSENT;
  long t = fs.size(tmp), m = fs.size(f.path);
  const char* name = f.path;
  if (m >= 0) {
    if (t != FILE_ABSENT) fs.remove(tmp);   // a save stopped before removing path: the temp file is not the copy
  } else if (t == FILE_ABSENT && m == FILE_ABSENT) {
    return 0;                                // nothing saved yet
  } else if (t == FILE_UNKNOWN || m == FILE_UNKNOWN) {
    f.hold = HOLD_UNKNOWN;                   // the temp file may be the only copy, or path may be there: can't tell
    f.size = FILE_UNKNOWN;                   // which to read, so read nothing and write nothing
    return 0;
  } else {                                   // path is gone, the temp file is there: the only copy
    m = t;
    if (!swapWhole(f, t) || !fs.rename(tmp, f.path)) {   // not a whole save: never renamed in as one
      name = tmp;
      f.in_tmp = true;
    }
  }
  f.size = m;
  f.part = !swapWhole(f, m);
  size_t want = (size_t)m < cap ? (size_t)m : cap;
  long got = want ? fs.read(name, dst, want) : 0;
  if (got != (long)want) {   // the file system said how long it is: stopping before that is an error, not its end
    f.hold = HOLD_READ;
    if (got < 0 || got > (long)want) got = 0;
  } else if (f.in_tmp && (size_t)m > cap) {
    f.hold = HOLD_EXTRA;     // the only copy holds more than was read: a save would drop the rest
  }
  return got;
}

bool swapRecover(const FileOps& fs, SwapFile& f) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), f.path);
  long t = fs.size(tmp);
  if (t == FILE_ABSENT) return true;
  long m = fs.size(f.path);
  if (m >= 0) {               // stopped before removing path: path is whole, the temp file isn't a copy of it
    fs.remove(tmp);           // (if this fails, the next save's write replaces the temp file)
    return true;
  }
  if (t == FILE_UNKNOWN || m == FILE_UNKNOWN) return false;   // the temp file may be the only copy
  // path is gone: the temp file is the only copy. It is renamed in when it is a whole save, or, when it isn't, only if
  // the boot read it to its end and nothing held the saves (the save that follows holds what was read from it).
  bool read_all = f.in_tmp && f.part && f.hold == HOLD_NONE && t == f.size;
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
  f.in_tmp = f.part = false;
  return true;
}

const char* swapFlags(const SwapFile& f) {
  static const char* const FLAGS[8] = { "", " only-in-tmp", " partial", " only-in-tmp partial", " held",
                                        " only-in-tmp held", " partial held", " only-in-tmp partial held" };
  return FLAGS[(f.in_tmp ? 1 : 0) | (f.part ? 2 : 0) | (f.hold ? 4 : 0)];
}

bool swapNote(const SwapFile& f, long got, char* line, size_t size) {
  const char* p = f.path;
  const char* t = f.in_tmp ? ".tmp" : "";
  if (f.hold == HOLD_UNKNOWN) {
    snprintf(line, size, "%s: can't tell what is on flash (a size query failed): nothing read, nothing saved before "
             "the next boot", p);
  } else if (f.hold == HOLD_READ) {
    snprintf(line, size, "%s%s: read error after %ld of %ld bytes: not saved before the next boot, which reads it "
             "again", p, t, got, f.size);
  } else if (f.hold == HOLD_EXTRA) {
    snprintf(line, size, "%s: only in %s.tmp, %ld bytes, more than a save writes: the first %ld read, unchecked; kept, "
             "nothing saved before the next boot", p, p, f.size, got);
  } else if (f.in_tmp && !f.part) {
    snprintf(line, size, "%s: only in %s.tmp (its rename failed): read there; saves wait until it renames", p, p);
  } else if (f.in_tmp) {
    snprintf(line, size, "%s: only in %s.tmp, %ld bytes, not a whole save (cut, or not ours): read, unchecked; kept "
             "until a save holds it", p, p, f.size);
  } else if (f.part) {
    snprintf(line, size, "%s: %ld bytes, not a whole save: %ld read, unchecked", p, f.size, got);
  } else {
    return false;
  }
  return true;
}
