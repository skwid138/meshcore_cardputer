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

// After MyMesh::begin(), which reads the identity file again: a public key other than the one read before means its
// read failed after ours succeeded (a fault in between), and it has already saved a new identity over the file.
bool identityReplaced(IdentityStep step, const uint8_t* seen, const uint8_t* loaded_pub);

#define IDENTITY_FILE_SIZE 96   // public key + private key (mesh::LocalIdentity::writeTo)
#define IDENTITY_PUB_SIZE  32   // the file starts with the public key
