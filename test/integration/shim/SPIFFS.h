#pragma once
// Host stand-in for Arduino's SPIFFS as store.cpp uses it, with faults (test/integration only).
// Modelled on framework-arduinoespressif32 3.20017 as lane F and review F verified it: a missing path opened "r"
// comes back as a directory (truthy, isDirectory(), reads nothing); File::write() reports what reached the stdio
// buffer and close() returns nothing; SPIFFS can't rename onto an existing name.
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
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
  long read_keep = -1;         // >= 0: a read stops after this many bytes (a flash read error: EIO)
  int stats = 0;
  // #9 6755551: a name listed whose data are gone (its other name removed, or a save writing it again cut): its size
  // is still listed, and a read fails with ENOENT once it reaches the gap (SPIFFS_ERR_DELETED)
  std::string gone_path;
  long gone_after = -1;        // >= 0: reading gone_path fails (ENOENT) past this many bytes
  int fd_reads = 0;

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
    write_keep = ops_left = read_keep = gone_after = -1;
    stat_fails = 0;
    stat_fail_path.clear();
    gone_path.clear();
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
  size_t fakeRead(uint8_t* buf, size_t len) { return read(buf, len); }   // read() and close() are macros below
  void fakeClose() { close(); }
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
  File fakeOpen(const char* path, const char* mode, bool create = false) { return open(path, mode, create); }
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

// #9's spiffsRead() (6755551, 651d296) (store.cpp) reads "/spiffs<path>" through the VFS (open/read/close) to see errno: ENOENT for a
// missing name and for data the file system reports deleted (READ_GONE), EIO for any other failure. Answered from the
// fake. A read that fails part-way returns -1 and nothing of that call, as store.cpp's comment says of ESP-IDF's SPIFFS
// (it reads 251 bytes a call, one page's data, so what came before is kept). Variadic function-like macros map open/read/close to
// fake* names: SPIFFS.open(...), f.read(...) and f.close() reach the aliases above, open(full, flags), read(fd, ...) and
// close(fd) the functions here.
struct FakeFd {
  std::string path;
  size_t pos;
};
inline std::map<int, FakeFd>& fakeFds() {
  static std::map<int, FakeFd> fds;
  return fds;
}
inline int fakeOpen(const char* full, int flags) {
  static const char base[] = "/spiffs";
  static int next_fd = 100;
  const char* p = full + sizeof(base) - 1;
  if (flags != O_RDONLY || strncmp(full, base, sizeof(base) - 1) != 0 || !fakefs.has(p)) {
    errno = ENOENT;
    return -1;
  }
  fakeFds()[next_fd] = FakeFd{ p, 0 };
  return next_fd++;
}
inline long fakeRead(int fd, void* buf, size_t len) {
  if (!fakeFds().count(fd)) {
    errno = EBADF;
    return -1;
  }
  fakefs.fd_reads++;
  FakeFd& f = fakeFds()[fd];
  const std::vector<uint8_t>& d = fakefs.files[f.path];
  size_t n = f.pos >= d.size() ? 0 : (d.size() - f.pos < len ? d.size() - f.pos : len);
  if (n && fakefs.gone_after >= 0 && fakefs.gone_path == f.path && f.pos + n > (size_t)fakefs.gone_after) {
    errno = ENOENT;
    return -1;
  }
  if (n && fakefs.read_keep >= 0 && f.pos + n > (size_t)fakefs.read_keep) {
    errno = EIO;
    return -1;
  }
  if (n) memcpy(buf, d.data() + f.pos, n);
  f.pos += n;
  return (long)n;
}
inline int fakeClose(int fd) { return fakeFds().erase(fd) ? 0 : -1; }
#define open(...) fakeOpen(__VA_ARGS__)
#define read(...) fakeRead(__VA_ARGS__)
#define close(...) fakeClose(__VA_ARGS__)
