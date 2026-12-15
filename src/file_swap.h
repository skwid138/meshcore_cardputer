#pragma once
// Saving a whole file so that a reset, power loss or full flash doesn't lose the previous one: write "<path>.tmp",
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
//
// SPIFFS's rename is not atomic: it writes the new name's header, then deletes the old one, so a power cut in between
// leaves "<path>" and "<path>.tmp" as two names of one file, and removing (or truncating) either deletes the data both
// name. So the boot never removes the temp file while path is there (it reads path), and when it read path whole it
// asks for a save at once (resave): left alone, SPIFFS's garbage collection, run by other files' writes, moves the
// pages the two names share and rewrites one name's index only, and the other then reads as missing. That save removes
// the temp file once the file is in RAM, and writes it again from there; while it runs, the file is only in RAM.
//
// A name listed whose data read as missing (READ_GONE: ESP-IDF's ENOENT for a deleted page) is uncertain too, not
// lost: the garbage collection moves a live page and deletes the original before it rewrites the file's index, so a
// power cut in between reads the same way with the data whole on flash, and a later collection can relink them. So it
// is kept and held, like a read error. Only a temp file that is a whole save, not empty, is read instead (path is then
// removed and it is renamed in, after it is in RAM): a save writes one from RAM that held path, after path, and one cut
// while it wrote its temp file leaves less (SPIFFS updates a file's size at the end of each write that reaches it, and
// Arduino's stdio buffer is 4096 bytes: 0 or a multiple of 4096, never a whole save of the log; 0 for the smaller
// files, which fit one buffer).
//
// Limits: a size says nothing about what a file holds, so a temp file cut exactly at a record boundary passes as a
// whole save (records are for the reader to check); the file system's "no such file" is trusted; and a second power
// cut while a save writes a two-names file again (above) leaves less than the file on flash, read as missing, and
// held: the saves stop until a decision to replace it (none is automatic).

#include <stddef.h>
#include <stdint.h>

#define FILE_ABSENT   (-1L)   // FileOps::size(): the file system says there is no such file
#define FILE_UNKNOWN  (-2L)   // FileOps::size(): the query failed; the file may be there and hold data

enum { READ_OK, READ_GONE, READ_FAILED };   // FileOps::read(): why it stopped before len

struct FileOps {
  bool (*write)(const char* path, const void* src, size_t len);   // create or truncate, write, close
  long (*size)(const char* path);                                  // its size, FILE_ABSENT or FILE_UNKNOWN
  bool (*remove)(const char* path);
  bool (*rename)(const char* from, const char* to);
  // Up to len bytes from its start into dst: how many, all of them before any that couldn't be read. *how: READ_OK
  // (read to len or to the end), READ_GONE (the file system says the name or its data are not there), READ_FAILED.
  long (*read)(const char* path, void* dst, size_t len, uint8_t* how);
};

// Why no save may write the file this session (swapLoad): the flash holds, or may hold, more than was read.
enum { HOLD_NONE, HOLD_UNKNOWN, HOLD_READ, HOLD_EXTRA };

// Which name the boot found listed with its data read as missing (READ_GONE; what it did about it: see swapLoad).
enum { GONE_NONE, GONE_PATH, GONE_TMP };

// A file saved this way: its name and what a whole save of it is, then what the boot found, which its saves go by.
struct SwapFile {
  const char* path;
  size_t   rec;         // a whole save: min..max records of rec bytes
  uint16_t min, max;
  bool     in_tmp;      // read from "<path>.tmp", the only copy: its rename failed, or it isn't a whole save
  bool     part;        // what was read isn't a whole save (a size no save writes): its whole records, unchecked
  uint8_t  hold;        // HOLD_*: saves fail without writing; the next boot reads the file again
  long     size;        // of the file read (FILE_ABSENT: nothing saved yet; FILE_UNKNOWN: couldn't tell)
  uint8_t  gone;        // GONE_*: a name listed with its data read as missing from some point (kept, held, unless a
                        // whole temp file was read instead)
  bool     renamed;     // the boot finished a save that stopped before its rename
  bool     resave;      // the boot left the file so that a save should follow at once (store.cpp): a temp file beside
                        // path read whole (maybe path's other name), or a whole temp file read instead of path (path
                        // read as missing and removed, or gone and the temp file's rename failed)
};

// At boot, before anything is saved: finish a swap that stopped part-way and read the file into dst (at most cap
// bytes; returns how many). The file read is path, or "<path>.tmp" while that is the only copy and its rename fails,
// or while it isn't a whole save: then it is never renamed in at boot, and a save renames it in, and at once replaces
// it, only when it was read to its end (the log in RAM then holds what it held). A temp file beside path is left
// alone (the save that follows removes it: resave when path was read whole). Sets f's boot state, and the holds:
//   HOLD_UNKNOWN  a size query failed where it decides what to read: nothing read (or, path read as missing, what
//                 was read of it)
//   HOLD_READ     the read stopped before the end of the file with an error, or its data read as missing (gone):
//                 what was read is in dst (whole records, when gone)
//   HOLD_EXTRA    the only copy is bigger than cap: its first cap bytes are in dst
// path read as missing beside a temp file that is a whole save, not empty: the temp file is read in place, then path
// removed and the temp file renamed in (resave); if it can't be read whole or path can't be removed, as for any other
// temp file beside it, or none: path's whole records read, held, nothing changed on flash.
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

// The health line's words for what the boot found and no save has cleared: "", or any of " only-in-tmp", " partial",
// " gone", " held", in that order.
const char* swapFlags(const SwapFile& f);

// The boot line for f after swapLoad() read got bytes: what the flash didn't hold as one whole, readable file, what
// the boot did about it, and what that means for saves. False (no line): it did, and the boot changed nothing.
bool swapNote(const SwapFile& f, long got, char* line, size_t size);
