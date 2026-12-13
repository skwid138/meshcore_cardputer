#include <stdio.h>
#include "file_swap.h"

static void tmpName(char* tmp, size_t size, const char* path) { snprintf(tmp, size, "%s.tmp", path); }

bool swapSave(const FileOps& fs, const char* path, const void* src, size_t len) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), path);
  swapRecover(fs, path);   // an earlier save stopped part-way: its temp file may be the only complete copy
  if (!fs.write(tmp, src, len) || fs.size(tmp) != (long)len) {   // e.g. flash full: keep the old file
    fs.remove(tmp);
    return false;
  }
  fs.remove(path);
  return fs.rename(tmp, path);
}

void swapRecover(const FileOps& fs, const char* path) {
  char tmp[32];
  tmpName(tmp, sizeof(tmp), path);
  if (fs.size(tmp) < 0) return;
  if (fs.size(path) >= 0) fs.remove(tmp);   // stopped while writing the temp file: the old file is intact
  else fs.rename(tmp, path);                // stopped after removing the old file: the temp file is complete
}
