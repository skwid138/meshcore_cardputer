// Host tests for src/data_guard.cpp (no Arduino, no hardware): ./test/host/run.sh
#include <stdio.h>
#include <string.h>
#include <vector>

#include "../../src/data_guard.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// ---- a synthetic partition behind the ReadFlash callback ----

static std::vector<uint8_t> flash;
static long fail_at = -1;   // a read that covers this offset fails

static bool readFake(uint32_t offset, uint8_t* dest, size_t len) {
  if (fail_at >= 0 && (long)offset <= fail_at && fail_at < (long)(offset + len)) return false;
  if (offset + len > flash.size()) return false;
  memcpy(dest, &flash[offset], len);
  return true;
}

static void erased(size_t size) {
  flash.assign(size, 0xFF);
  fail_at = -1;
}

static void putLittlefsSuperblock(size_t block) {   // revision, tag, then the magic (littlefs lfs.c)
  memcpy(&flash[block * 4096 + 8], "littlefs", 8);
}

static DataProbe probe() { return probeData(readFake, flash.size()); }

// ---- probe ----

static void testProbe() {
  erased(0x70000);
  CHECK(probe() == PROBE_ERASED);

  erased(0x180000);   // default_8MB data partition
  CHECK(probe() == PROBE_ERASED);

  erased(0x70000);
  flash[flash.size() - 1] = 0x00;   // one programmed byte at the very end
  CHECK(probe() == PROBE_UNKNOWN);

  erased(0x70000);
  flash[4096] = 0x7F;   // one bit at the start of block 1
  CHECK(probe() == PROBE_UNKNOWN);

  erased(0x70000);
  putLittlefsSuperblock(0);
  CHECK(probe() == PROBE_LITTLEFS);

  erased(0x70000);
  putLittlefsSuperblock(1);   // LittleFS keeps its superblock in block 0 or 1
  CHECK(probe() == PROBE_LITTLEFS);

  erased(0x70000);
  memcpy(&flash[2 * 4096 + 8], "littlefs", 8);   // block 2 is not a superblock position
  CHECK(probe() == PROBE_UNKNOWN);

  erased(0x70000);
  for (size_t i = 0; i < 4096; i++) flash[i] = (uint8_t)(i * 7);   // e.g. a SPIFFS volume or stale code
  CHECK(probe() == PROBE_UNKNOWN);

  erased(0x70000);
  fail_at = 0x30000;   // a read error must never be taken for an empty partition
  CHECK(probe() == PROBE_READ_ERROR);

  erased(0x70000);
  fail_at = 0x70000 - 1;   // ... including in the very last chunk
  CHECK(probe() == PROBE_READ_ERROR);

  erased(0x70000);
  putLittlefsSuperblock(0);
  fail_at = 0x20000;   // recognised data, then a read error: still not erased
  CHECK(probe() != PROBE_ERASED);

  erased(4096 + 100);   // a size that is not a whole number of chunks
  flash[flash.size() - 1] = 0x00;
  CHECK(probe() == PROBE_UNKNOWN);

  erased(0);
  CHECK(probe() != PROBE_ERASED);   // nothing to read is no evidence of emptiness
}

// ---- what to do after a failed mount ----

static void testFormatDecision() {
  // no data partition: nothing to format, nothing to ask
  CHECK(!formatNeedsOwner(false, PROBE_ERASED));
  CHECK(!formatNeedsOwner(false, PROBE_UNKNOWN));
  CHECK(!shouldFormat(false, PROBE_ERASED, true));
  CHECK(!shouldFormat(false, PROBE_LITTLEFS, true));

  // first boot: a verified erased partition is formatted without asking (as before)
  CHECK(!formatNeedsOwner(true, PROBE_ERASED));
  CHECK(shouldFormat(true, PROBE_ERASED, false));

  // anything else needs the owner, and declining keeps the data
  const DataProbe others[] = { PROBE_LITTLEFS, PROBE_UNKNOWN, PROBE_READ_ERROR };
  for (DataProbe p : others) {
    CHECK(formatNeedsOwner(true, p));
    CHECK(!shouldFormat(true, p, false));
    CHECK(shouldFormat(true, p, true));
  }
}

// ---- before MeshCore loads (or silently creates) its identity ----

// What the boot-time check saw (main.cpp identityCheck): the volume's file list, then the identity file itself.
static IdentityFacts volume(int files, bool id_listed) {   // the list was read; the identity file didn't open
  IdentityFacts f = {};
  f.listed = true;
  f.files = files;
  f.id_listed = id_listed;
  f.id_size = f.id_read = -1;
  return f;
}

static IdentityFacts unlisted() {   // the file list couldn't be read
  IdentityFacts f = volume(0, false);
  f.listed = false;
  return f;
}

static IdentityFacts opened(IdentityFacts f, long size, long read) {   // ... it opened: its size, and what read back
  f.id_opened = true;
  f.id_size = size;
  f.id_read = read;
  return f;
}

static void testIdentityStep() {
  // a whole identity reads back: MeshCore will load the same bytes
  CHECK(identityStep(opened(volume(5, true), 96, 96)) == ID_LOAD);    // the usual case: an existing node
  CHECK(identityStep(opened(volume(1, true), 96, 96)) == ID_LOAD);    // identity only (not onboarded yet)
  CHECK(identityStep(opened(volume(5, true), 128, 96)) == ID_LOAD);   // MeshCore reads the first 96 bytes
  CHECK(identityStep(opened(unlisted(), 96, 96)) == ID_LOAD);         // a file list error elsewhere doesn't matter

  // nothing on the volume at all: the first boot after the format
  CHECK(identityStep(volume(0, false)) == ID_CREATE);

  // no identity next to other files (settings, contacts, another app's files...)
  CHECK(identityStep(volume(3, false)) == ID_MISSING);
  CHECK(identityStep(volume(1, false)) == ID_MISSING);

  // shorter than an identity (a save cut off): evidence of an earlier one, even with nothing else on the volume
  CHECK(identityStep(opened(volume(1, true), 0, 0)) == ID_TRUNCATED);
  CHECK(identityStep(opened(volume(1, true), 95, 95)) == ID_TRUNCATED);
  CHECK(identityStep(opened(volume(4, true), 40, 40)) == ID_TRUNCATED);

  // the size says whole but the read comes up short (a flash or file system error). MeshCore's own read would fail
  // the same way and silently save a new identity over it, so the size alone must not let it through
  CHECK(identityStep(opened(volume(5, true), 96, 40)) == ID_UNREADABLE);
  CHECK(identityStep(opened(volume(1, true), 96, 0)) == ID_UNREADABLE);
  CHECK(identityStep(opened(volume(5, true), 50, 10)) == ID_UNREADABLE);   // short, and not even that reads back
  CHECK(identityStep(opened(unlisted(), 96, 40)) == ID_UNREADABLE);
  // listed, but it won't open
  CHECK(identityStep(volume(1, true)) == ID_UNREADABLE);
  CHECK(identityStep(volume(6, true)) == ID_UNREADABLE);

  // the file list can't be read and no identity opens: nothing shows the volume is fresh
  CHECK(identityStep(unlisted()) == ID_UNKNOWN);
}

// ---- synthetic identities ----

static void identityBytes(uint8_t file[IDENTITY_FILE_SIZE], uint8_t a, uint8_t b) {   // 96 made-up bytes
  for (int i = 0; i < IDENTITY_FILE_SIZE; i++) file[i] = (uint8_t)(a + i * 3 + (i >= 48 ? b : 0));
}

// ---- while MeshCore starts: the fence on its identity writes ----

static void testFence() {
  CHECK(!identityWritable(ID_LOAD));   // an identity was found and loads: it must not change
  const IdentityStep others[] = { ID_CREATE, ID_TRUNCATED, ID_MISSING, ID_UNREADABLE, ID_UNKNOWN };
  for (IdentityStep step : others) CHECK(identityWritable(step));   // the first boot, or the owner agreed

  // closed: every way of changing the identity file is refused, reading it isn't
  const char* writes[] = { "w", "a", "r+", "w+", "a+", "wb" };
  for (const char* mode : writes) CHECK(fenceRefuses(false, IDENTITY_FILE, mode));
  CHECK(fenceRefuses(false, IDENTITY_FILE, nullptr));   // remove, rename
  CHECK(!fenceRefuses(false, IDENTITY_FILE, "r"));
  CHECK(!fenceRefuses(false, IDENTITY_FILE, "rb"));

  // other files pass, including names that only start or end like it
  CHECK(!fenceRefuses(false, "/prefs.json", "w"));
  CHECK(!fenceRefuses(false, "/contacts3", nullptr));
  CHECK(!fenceRefuses(false, "/identity/_main.id.tmp", "w"));
  CHECK(!fenceRefuses(false, "/identity/_main.i", "w"));
  CHECK(!fenceRefuses(false, "/identity", "w"));
  CHECK(!fenceRefuses(false, nullptr, "w"));

  // open: MeshCore may save the new identity
  for (const char* mode : writes) CHECK(!fenceRefuses(true, IDENTITY_FILE, mode));
  CHECK(!fenceRefuses(true, IDENTITY_FILE, nullptr));
}

// ---- after MeshCore's begin(): does the file hold the identity it runs with? ----

static void testIdentitySettled() {
  uint8_t seen[IDENTITY_FILE_SIZE], other[IDENTITY_FILE_SIZE], now[IDENTITY_FILE_SIZE], none[IDENTITY_FILE_SIZE] = {};
  identityBytes(seen, 0x11, 0x22);
  identityBytes(other, 0x33, 0x44);   // the identity MeshCore makes when its own read fails

  // loaded: MeshCore runs with what the check read, and the file still holds it
  memcpy(now, seen, sizeof(now));
  CHECK(identitySettled(ID_LOAD, seen, ID_LOAD, now, seen));
  // its read failed after ours: it runs with a new identity, whose save the fence refused (file unchanged)
  CHECK(!identitySettled(ID_LOAD, seen, ID_LOAD, now, other));
  // ... or that save got through anyway: the file changed along with it
  CHECK(!identitySettled(ID_LOAD, seen, ID_LOAD, other, other));
  // the file no longer reads back whole
  const IdentityStep broken[] = { ID_CREATE, ID_TRUNCATED, ID_MISSING, ID_UNREADABLE, ID_UNKNOWN };
  for (IdentityStep now_step : broken) CHECK(!identitySettled(ID_LOAD, seen, now_step, now, seen));
  // any byte of the 96 counts, the last one included
  now[95] ^= 0x01;
  CHECK(!identitySettled(ID_LOAD, seen, ID_LOAD, now, seen));
  memcpy(now, seen, sizeof(now));
  uint8_t running[IDENTITY_FILE_SIZE];
  memcpy(running, seen, sizeof(running));
  running[95] ^= 0x01;
  CHECK(!identitySettled(ID_LOAD, seen, ID_LOAD, now, running));
  CHECK(!identitySettled(ID_LOAD, seen, ID_LOAD, running, running));

  // created (first boot, or the owner agreed): the new identity must read back from the file
  const IdentityStep created[] = { ID_CREATE, ID_TRUNCATED, ID_MISSING, ID_UNREADABLE };
  for (IdentityStep step : created) {
    CHECK(identitySettled(step, none, ID_LOAD, other, other));
    CHECK(!identitySettled(step, none, ID_LOAD, seen, other));   // the file holds another one (the old)
    for (IdentityStep now_step : broken) CHECK(!identitySettled(step, none, now_step, other, other));   // not saved
  }
}

int main() {
  testProbe();
  testFormatDecision();
  testIdentityStep();
  testFence();
  testIdentitySettled();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
