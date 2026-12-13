#pragma once
// When store.cpp saves the message log. A change is saved LAZY_QUIET_MS after the last change, as before, and no
// later than LAZY_MAX_MS after the first change not yet saved, so a steady stream of changes (messages, repeats,
// ACKs less than 5 s apart) can't keep moving the save back. Only a save that completed (the new file written, its
// size checked and swapped in: file_swap.h) clears the changes; one that fails leaves them unsaved, and the next
// attempt follows LAZY_RETRY_MS later, however many changes come in between. storeFlush() (power off, reboot) tries
// at once. No Arduino here, so it is tested on the host (test/host).

#include <stdint.h>

#define LAZY_QUIET_MS  5000    // after the last change
#define LAZY_MAX_MS    30000   // after the first unsaved change, at the latest
#define LAZY_RETRY_MS  30000   // after a failed attempt

struct LazySave {
  bool     unsaved;    // changes since the last completed save
  bool     failing;    // the last attempt failed: the next one waits for the retry time
  uint32_t due;        // millis() of the next attempt, while unsaved
  uint32_t latest;     // LAZY_MAX_MS after the first unsaved change
  uint32_t attempts, completed, failed;   // since boot
};

void lazyChanged(LazySave& s, uint32_t now);             // a change to save
bool lazyDue(const LazySave& s, uint32_t now);           // time for an attempt
void lazyAttempted(LazySave& s, uint32_t now, bool ok);  // after one: ok = it completed
