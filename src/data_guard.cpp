#include <string.h>
#include "data_guard.h"

#define CHUNK        512
#define BLOCK_SIZE   4096   // LittleFS keeps its superblock in block 0 or 1 (littlefs lfs.c)

static bool littlefsMagic(const uint8_t* chunk) {   // revision (4), tag (4), then "littlefs"
  return memcmp(chunk + 8, "littlefs", 8) == 0;
}

// Reads the whole partition: a single programmed byte anywhere means it is not empty.
DataProbe probeData(ReadFlash read, uint32_t size) {
  if (size == 0) return PROBE_UNKNOWN;
  uint8_t buf[CHUNK];
  bool erased = true, littlefs = false;
  for (uint32_t off = 0; off < size; off += CHUNK) {
    size_t len = size - off < CHUNK ? size - off : CHUNK;
    if (!read(off, buf, len)) return PROBE_READ_ERROR;
    if ((off == 0 || off == BLOCK_SIZE) && len >= 16 && littlefsMagic(buf)) littlefs = true;
    for (size_t i = 0; i < len && erased; i++) erased = buf[i] == 0xFF;
  }
  if (erased) return PROBE_ERASED;
  return littlefs ? PROBE_LITTLEFS : PROBE_UNKNOWN;
}

bool formatNeedsOwner(bool found, DataProbe probe) {
  return found && probe != PROBE_ERASED;
}

bool shouldFormat(bool found, DataProbe probe, bool owner_agreed) {
  if (!found) return false;
  if (probe == PROBE_ERASED) return true;   // first boot: nothing to lose
  return owner_agreed;
}

IdentityStep identityStep(const IdentityFacts& f) {
  if (f.id_opened) {
    if (f.id_read >= IDENTITY_FILE_SIZE) return ID_LOAD;   // what LocalIdentity::readFrom() needs
    if (f.id_size < IDENTITY_FILE_SIZE && f.id_read == f.id_size) return ID_TRUNCATED;
    return ID_UNREADABLE;   // the read came up short of what the file holds: never judge by the size alone
  }
  if (!f.listed) return ID_UNKNOWN;
  if (f.id_listed) return ID_UNREADABLE;   // listed, but it won't open
  return f.files == 0 ? ID_CREATE : ID_MISSING;
}

bool identityWritable(IdentityStep step) {
  return step != ID_LOAD;   // the other steps reach MeshCore only on the first boot or with the owner's agreement
}

bool fenceRefuses(bool writable, const char* path, const char* mode) {
  if (writable || !path || strcmp(path, IDENTITY_FILE) != 0) return false;   // MeshCore names it exactly so
  return !mode || strpbrk(mode, "wa+") != NULL;   // write, append or update ("w" truncates at once), remove, rename
}

bool identitySettled(IdentityStep step, const uint8_t* seen, IdentityStep now_step, const uint8_t* now_file,
                     const uint8_t* running) {
  if (now_step != ID_LOAD) return false;   // no whole identity on the volume now
  if (memcmp(now_file, running, IDENTITY_FILE_SIZE) != 0) return false;   // MeshCore runs with another one
  return step != ID_LOAD || memcmp(seen, running, IDENTITY_FILE_SIZE) == 0;   // and a loaded one is the one read
}
