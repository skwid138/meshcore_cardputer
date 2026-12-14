#pragma once
// Saving a whole file so that a reset, power loss or full flash never loses the previous one: write "<path>.tmp",
// check that all of it is there, then swap it in. SPIFFS can't rename onto an existing file, so the old one goes
// first; swapRecover() finishes a swap that stopped in between (at boot, and before the next save). A save never
// overwrites the only complete copy: while the temp file is that copy and its rename keeps failing, a save writes
// nothing and fails (on a nearly full SPIFFS a failed rename can keep failing until something else frees space).
// The file system is reached through FileOps (store.cpp: SPIFFS; host tests: a fake that fails or stops at any step).
// No Arduino here, so it is tested on the host (test/host).
//
// Why the size check: Arduino's File::write() returns what reached the stdio buffer, and File::close() returns
// nothing, so a write that fails when the buffer is flushed at close (e.g. the flash is full) goes unseen. The file's
// size, read back after closing, is what the file system holds.

#include <stddef.h>

struct FileOps {
  bool (*write)(const char* path, const void* src, size_t len);   // create or truncate, write, close
  long (*size)(const char* path);                                  // -1: no such file
  bool (*remove)(const char* path);
  bool (*rename)(const char* from, const char* to);
};

// True only when path now holds src: written, its size checked, swapped in. False: path holds the previous file, or
// (if the last step failed) nothing, with the new one complete in "<path>.tmp" for swapRecover() to finish, or
// (if the earlier save's temp file still couldn't be renamed in) nothing, with the previous one in "<path>.tmp",
// untouched.
bool swapSave(const FileOps& fs, const char* path, const void* src, size_t len);
// False: "<path>.tmp" is still the only complete copy (path is gone and the rename failed); don't write over it.
bool swapRecover(const FileOps& fs, const char* path);
