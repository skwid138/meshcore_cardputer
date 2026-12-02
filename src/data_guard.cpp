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

IdentityStep identityStep(long id_size, bool other_files) {
  if (id_size >= IDENTITY_FILE_SIZE) return ID_LOAD;
  return other_files ? ID_ASK : ID_CREATE;   // fresh volume, or a first boot cut off while saving it
}
