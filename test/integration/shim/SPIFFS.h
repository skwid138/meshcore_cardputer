#pragma once
// Host stand-in for Arduino's SPIFFS as store.cpp uses it, with faults (test/integration only).
// Modelled on framework-arduinoespressif32 3.20017 as lane F and review F verified it: a missing path opened "r"
// comes back as a directory (truthy, isDirectory(), reads nothing); File::write() reports what reached the stdio
// buffer and close() returns nothing; SPIFFS can't rename onto an existing name.
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <map>
#include <string>
#include <vector>

struct FakeFs {
  std::map<std::string, std::vector<uint8_t>> files;
  bool rename_fails = false;   // every rename fails (e.g. a nearly full SPIFFS with nothing to collect)
  bool remove_fails = false;
  long write_keep = -1;        // >= 0: a file written keeps at most this many bytes (the flush at close failed)
  long ops_left = -1;          // >= 0: the power is cut after this many more changes; later ones never happen
  bool cut = false;
  int opens_w = 0, writes = 0, removes = 0, renames = 0, formats = 0;
  // #9 (0fd767e) asks stat() for a size (store.cpp spiffsSize): a failed query is EIO, not ENOENT
  std::string stat_fail_path;  // "" = any path
  int stat_fails = 0;          // > 0: that many queries of stat_fail_path fail with EIO
  long read_keep = -1;         // >= 0: a read stops after this many bytes (a flash read error, short)
  int stats = 0;

  bool change() {   // one change to the flash; false: the power was cut before it
    if (cut) return false;
    if (ops_left == 0) {
      cut = true;
      return false;
    }
    if (ops_left > 0) ops_left--;
    return true;
  }
  bool has(const char* p) const { return files.count(p) != 0; }
  void clearFaults() {
    rename_fails = remove_fails = false;
    write_keep = ops_left = read_keep = -1;
    stat_fails = 0;
    stat_fail_path.clear();
    cut = false;
  }
};
extern FakeFs fakefs;

class File {
  std::string path;
  bool valid = false, dir = false, writing = false;
  size_t pos = 0;

public:
  File() { }
  File(const char* p, bool is_dir, bool w) : path(p), valid(true), dir(is_dir), writing(w) { }
  explicit operator bool() const { return valid; }
  bool isDirectory() const { return dir; }
  size_t size() const { return valid && !dir && fakefs.has(path.c_str()) ? fakefs.files[path].size() : 0; }
  size_t read(uint8_t* buf, size_t len) {
    if (!valid || dir || writing || !fakefs.has(path.c_str())) return 0;
    const std::vector<uint8_t>& d = fakefs.files[path];
    size_t n = pos >= d.size() ? 0 : (d.size() - pos < len ? d.size() - pos : len);
    if (fakefs.read_keep >= 0 && pos + n > (size_t)fakefs.read_keep) n = pos >= (size_t)fakefs.read_keep ? 0 : fakefs.read_keep - pos;
    if (n) memcpy(buf, d.data() + pos, n);
    pos += n;
    return n;
  }
  size_t write(const uint8_t* buf, size_t len) {
    if (!valid || !writing) return 0;
    fakefs.writes++;
    std::vector<uint8_t>& d = fakefs.files[path];
    size_t n = len;
    bool was_cut = fakefs.cut;
    if (!fakefs.change()) n = was_cut ? 0 : len / 2;   // cut while writing: part of it reached the flash
    if (fakefs.write_keep >= 0) {
      size_t keep = (size_t)fakefs.write_keep;
      n = d.size() >= keep ? 0 : (d.size() + n > keep ? keep - d.size() : n);
    }
    d.insert(d.end(), buf, buf + n);
    return fakefs.cut ? n : len;   // the stdio buffer took it all (a failed flush at close goes unseen)
  }
  void close() { valid = false; }
};

struct FakeSpiffs {
  File open(const char* path, const char* mode, bool create = false) {
    (void)create;
    if (mode[0] == 'r') return fakefs.has(path) ? File(path, false, false) : File(path, true, false);
    fakefs.opens_w++;
    if (!fakefs.change()) return File();
    fakefs.files[path].clear();   // "w": created or truncated
    return File(path, false, true);
  }
  bool exists(const char* path) { return fakefs.has(path); }
  bool remove(const char* path) {
    fakefs.removes++;
    if (!fakefs.change() || fakefs.remove_fails || !fakefs.has(path)) return false;
    fakefs.files.erase(path);
    return true;
  }
  bool rename(const char* from, const char* to) {
    fakefs.renames++;
    if (!fakefs.change() || fakefs.rename_fails || !fakefs.has(from) || fakefs.has(to)) return false;
    fakefs.files[to] = fakefs.files[from];
    fakefs.files.erase(from);
    return true;
  }
  bool format() {
    fakefs.formats++;
    fakefs.files.clear();
    return true;
  }
};
extern FakeSpiffs SPIFFS;

// #9's spiffsSize() (store.cpp) calls stat("/spiffs<path>") (SPIFFS.begin()'s base path): answered from the fake, with
// ENOENT for a missing file and EIO for an injected failure. A function-like macro, so `struct stat` is untouched.
inline int fakeStat(const char* full, struct stat* st) {
  static const char base[] = "/spiffs";
  fakefs.stats++;
  if (strncmp(full, base, sizeof(base) - 1) != 0) {
    errno = ENOENT;
    return -1;
  }
  const char* p = full + sizeof(base) - 1;
  if (fakefs.stat_fails > 0 && (fakefs.stat_fail_path.empty() || fakefs.stat_fail_path == p)) {
    fakefs.stat_fails--;
    errno = EIO;
    return -1;
  }
  if (!fakefs.has(p)) {
    errno = ENOENT;
    return -1;
  }
  memset(st, 0, sizeof(*st));
  st->st_size = (off_t)fakefs.files[p].size();
  return 0;
}
#define stat(p, s) fakeStat(p, s)
