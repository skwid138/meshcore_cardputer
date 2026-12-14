#pragma once
// Saving a whole file so that a reset, power loss or full flash never loses the previous one: write "<path>.tmp",
// check that all of it is there, then swap it in. SPIFFS can't rename onto an existing file, so the old one goes
// first; swapRecover() finishes a swap that stopped in between (at boot, and before the next save). A save never
// overwrites the only complete copy: while the temp file is that copy and its rename keeps failing, a save writes
// nothing and fails (on a nearly full SPIFFS a failed rename can keep failing until something else frees space), and
// the boot reads the file from there (swapLoad), so the log it then saves still holds it.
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

// At boot, before a file is read: finish a swap that stopped (swapRecover) and find the data. Writes the name of the
// file to read into name and returns its size (-1: no file, nothing saved yet). That is path; or, when path is gone
// and its temp file is still there because the rename failed again, "<path>.tmp", the only copy: read it where it is,
// as if it had been renamed in. That copy is never removed, truncated or written over: swapSave() writes nothing
// while it is the only copy, and the first save after a rename works again finishes the swap, so a log read from it
// is saved with it. What it holds is not checked here (its size: wholeRecords()).
long swapLoad(const FileOps& fs, const char* path, char* name, size_t size);

// True when size bytes are whole records of rec bytes, at most max of them: what a save of such a file writes. A
// file cut at a record boundary passes too; what the records hold is for the reader to check.
bool wholeRecords(long size, size_t rec, size_t max);
