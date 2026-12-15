#pragma once
// Decisions that stop the data partition and the identity being wiped by accident. No Arduino here, so it is tested
// on the host (test/host).

#include <stddef.h>
#include <stdint.h>

// What a data partition that failed to mount actually holds. Only a fully read, all-0xFF partition counts as empty:
// a mount error alone is no proof that there is nothing to lose (another firmware's LittleFS, damaged SPIFFS, a
// partition shared under a launcher, a flash read error).
enum DataProbe { PROBE_ERASED, PROBE_LITTLEFS, PROBE_UNKNOWN, PROBE_READ_ERROR };

typedef bool (*ReadFlash)(uint32_t offset, uint8_t* dest, size_t len);
DataProbe probeData(ReadFlash read, uint32_t size);

// After a failed mount. found: there is a data partition at all.
bool formatNeedsOwner(bool found, DataProbe probe);              // show the format warning
bool shouldFormat(bool found, DataProbe probe, bool owner_agreed);

#define IDENTITY_FILE      "/identity/_main.id"   // MeshCore's (DataStore: IdentityStore(fs, "/identity"), "_main")
#define IDENTITY_FILE_SIZE 96   // public key (32), then the private key (64) (mesh::LocalIdentity::writeTo)
#define IDENTITY_PUB_SIZE  32

// Before MeshCore loads its identity. MyMesh::begin() makes and saves a new one, without asking, whenever
// /identity/_main.id doesn't exist, won't open or reads back short of 96 bytes. These facts come from read-only
// checks made before anything writes to the volume (main.cpp identityCheck).
struct IdentityFacts {
  bool listed;      // the volume's file list was read to the end without an error
  int  files;       // files in that list, the identity included
  bool id_listed;   // the identity file is in it
  bool id_opened;   // the identity file opened for reading
  long id_size;     // its size as the file system reports it, -1 = not opened
  long id_read;     // bytes that actually read back from its start (up to IDENTITY_FILE_SIZE), -1 = not opened
};

enum IdentityStep {
  ID_LOAD,         // a whole identity reads back: MeshCore loads the same bytes
  ID_CREATE,       // nothing at all on the volume (the first boot): MeshCore creates the identity
  ID_TRUNCATED,    // shorter than an identity, e.g. a save cut off: ask before replacing it
  ID_MISSING,      // no identity next to other files: ask before creating one
  ID_UNREADABLE,   // there, but it won't open or a read fails: keep it for recovery, replace it only if asked
  ID_UNKNOWN       // no identity opens and the file list can't be read: nothing shows the volume is fresh
};
IdentityStep identityStep(const IdentityFacts& f);

// While MeshCore starts (MyMesh::begin()), its file operations go through a fence (identity_fence.h). It may write
// its identity file only when a new identity is expected: the first boot, or the owner agreed to replace the old
// one. With a loaded identity, a save can only follow its own read failing after the check's (a fault in between):
// refusing it keeps the file as it is, where MeshCore would otherwise save a new identity over it.
bool identityWritable(IdentityStep step);
// For each operation through the fence: an open with mode, or a remove or rename (mode NULL). True = refuse it.
bool fenceRefuses(bool writable, const char* path, const char* mode);

// After MyMesh::begin(), before the radio or Bluetooth use the identity: the file must now hold exactly the identity
// MeshCore runs with (running, in file order: public key, then private key) and, for a loaded identity, the bytes
// the check read before (seen). now_step and now_file come from the same read-only check, made again. False = stop.
bool identitySettled(IdentityStep step, const uint8_t* seen, IdentityStep now_step, const uint8_t* now_file,
                     const uint8_t* running);
