#pragma once
// Saving a whole file so that a reset, power loss or full flash never loses the previous one: write "<path>.tmp",
// check that all of it is there, then swap it in. SPIFFS can't rename onto an existing file, so the old one goes
// first; the next boot or save finishes a swap that stopped in between. A save never writes over a copy that may be
// the only one: while the temp file is the only copy and its rename keeps failing (on a nearly full SPIFFS a failed
// rename can keep failing until something else frees space), saves write nothing and fail, and the boot reads the
// file from there (swapLoad), so the first save that gets through finishes the swap and saves what was read with it.
// The file system is reached through FileOps (store.cpp: SPIFFS; host tests: a fake that fails or stops at any step).
// No Arduino here, so it is tested on the host (test/host).
//
// Why the size check: Arduino's File::write() returns what reached the stdio buffer, and File::close() returns
// nothing, so a write that fails when the buffer is flushed at close (e.g. the flash is full) goes unseen. The file's
// size, read back after closing, is what the file system holds.
//
// What can't be told apart is kept. A size query that fails is not "no such file" (FILE_UNKNOWN), a read that stops
// before the end of the file is an error, not its end, and a temp file that is the only copy but not the size of a
// whole save (cut while it was written, or not written by this firmware) is not renamed in as if it were one. In each
// case nothing on flash is removed, truncated, written over or renamed over before a save holds all of it.
// Limits: a size says nothing about what a file holds, so a temp file cut exactly at a record boundary passes as a
// whole save (records are for the reader to check), and the file system's "no such file" is trusted.

#include <stddef.h>
#include <stdint.h>

#define FILE_ABSENT   (-1L)   // FileOps::size(): the file system says there is no such file
#define FILE_UNKNOWN  (-2L)   // FileOps::size(): the query failed; the file may be there and hold data

struct FileOps {
  bool (*write)(const char* path, const void* src, size_t len);   // create or truncate, write, close
  long (*size)(const char* path);                                  // its size, FILE_ABSENT or FILE_UNKNOWN
  bool (*remove)(const char* path);
  bool (*rename)(const char* from, const char* to);
  long (*read)(const char* path, void* dst, size_t len);           // up to len bytes from its start: how many were
};                                                                 // read (-1: it didn't open)

// Why no save may write the file this session (swapLoad): the flash holds, or may hold, more than was read.
enum { HOLD_NONE, HOLD_UNKNOWN, HOLD_READ, HOLD_EXTRA };

// A file saved this way: its name and what a whole save of it is, then what the boot found, which its saves go by.
struct SwapFile {
  const char* path;
  size_t   rec;         // a whole save: min..max records of rec bytes
  uint16_t min, max;
  bool     in_tmp;      // read from "<path>.tmp", the only copy: its rename failed, or it isn't a whole save
  bool     part;        // what was read isn't a whole save (a size no save writes): its whole records, unchecked
  uint8_t  hold;        // HOLD_*: saves fail without writing; the next boot reads the file again
  long     size;        // of the file read (FILE_ABSENT: nothing saved yet; FILE_UNKNOWN: couldn't tell)
};

// At boot, before anything is saved: finish a swap that stopped part-way and read the file into dst (at most cap
// bytes; returns how many). The file read is path, or "<path>.tmp" while that is the only copy and its rename fails,
// or while it isn't a whole save: then it is never renamed in at boot, and a save renames it in, and at once replaces
// it, only when it was read to its end (the log in RAM then holds what it held). Sets f's boot state, and the holds:
//   HOLD_UNKNOWN  a size query failed where it decides what to read: nothing read
//   HOLD_READ     the read stopped before the end of the file: what was read is in dst
//   HOLD_EXTRA    the only copy is bigger than cap: its first cap bytes are in dst
// path itself bigger than cap is read up to cap, as before (the last save of whatever wrote it); part says so.
long swapLoad(const FileOps& fs, SwapFile& f, void* dst, size_t cap);

// True only when path now holds src: written, its size checked, swapped in. False: path holds the previous file, or
// (if the last step failed) nothing, with the new one complete in "<path>.tmp" for the next boot or save to finish,
// or the save wrote nothing (a hold; or a temp file that may be the only copy can't be renamed in).
bool swapSave(const FileOps& fs, SwapFile& f, const void* src, size_t len);

// Before a save writes the temp file: true when the temp file is not a copy that may be the only one (there is none,
// path is there, or it was just renamed in). False: keep it, and write nothing.
bool swapRecover(const FileOps& fs, SwapFile& f);

// True when size bytes are a whole save of f: whole records, min..max of them.
bool swapWhole(const SwapFile& f, long size);

// The health line's words for what the boot found and no save has cleared: "", " only-in-tmp", " partial", " held", ...
const char* swapFlags(const SwapFile& f);

// The boot line for f after swapLoad() read got bytes: what the flash didn't hold as one whole, readable file, and
// what that means for saves. False (no line): it did.
bool swapNote(const SwapFile& f, long got, char* line, size_t size);
