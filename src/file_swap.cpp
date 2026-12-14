#include <stdio.h>
#include "file_swap.h"

static void tmpName(char* tmp, size_t size, const char* path) { snprintf(tmp, size, "%s.tmp", path); }

bool swapSave(const FileOps& fs, const char* path, const void* src, size_t len) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), path);
  if (!swapRecover(fs, path)) return false;   // an earlier save stopped part-way and its temp file, the only
                                               // complete copy, still can't be renamed in: writing would replace it
  if (!fs.write(tmp, src, len) || fs.size(tmp) != (long)len) {   // e.g. flash full: keep the old file
    fs.remove(tmp);
    return false;
  }
  fs.remove(path);
  return fs.rename(tmp, path);
}

bool swapRecover(const FileOps& fs, const char* path) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), path);
  if (fs.size(tmp) < 0) return true;
  if (fs.size(path) >= 0) {   // stopped while writing the temp file: the old file is intact
    fs.remove(tmp);           // (if this fails, the next save's write replaces the partial temp file)
    return true;
  }
  return fs.rename(tmp, path);   // stopped after removing the old file: the temp file is complete
}

long swapLoad(const FileOps& fs, const char* path, char* name, size_t size) {
  swapRecover(fs, path);   // when its rename fails, path is gone and the temp file is the only copy
  snprintf(name, size, "%s", path);
  long n = fs.size(name);
  if (n >= 0) return n;   // also when recovery's rename failed because path is there after all (a failed query)
  tmpName(name, size, path);
  n = fs.size(name);
  if (n < 0) snprintf(name, size, "%s", path);   // neither file: nothing saved yet
  return n;
}

bool wholeRecords(long size, size_t rec, size_t max) {
  return size >= 0 && (size_t)size % rec == 0 && (size_t)size / rec <= max;
}
