// Host tests for src/lazy_save.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// A fake clock and store.cpp's loop: every loop step asks lazyDue() and, when it says so, makes an attempt whose
// result the test chooses (fault injection). What is on flash is modelled by the time of the last completed save:
// it holds every change made up to then. A power cut at any moment loses the changes made since. storeFlush() (the
// power off's save) is modelled too: one attempt at once if anything is unsaved.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/lazy_save.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// ---- the device: a clock, the log's changes and store.cpp's loop

struct Device {
  LazySave s = {};
  uint32_t now = 0;
  bool (*result)(int attempt) = NULL;   // NULL: every attempt completes
  int attempts = 0;
  uint32_t attempt_at[4096];
  // the oldest change not on flash yet (valid while pending), and the worst loss a power cut would have caused
  bool pending = false;
  uint32_t oldest_unsaved = 0;
  uint32_t worst_loss = 0;

  void change() {
    lazyChanged(s, now);
    if (!pending) { pending = true; oldest_unsaved = now; }
  }
  void attempt() {   // store.cpp msgsSave()
    bool ok = result ? result(attempts) : true;
    if (attempts < 4096) attempt_at[attempts] = now;
    attempts++;
    lazyAttempted(s, now, ok);
    if (ok) pending = false;   // the save wrote the whole log as it is now
  }
  void loopOnce() {   // store.cpp storeLoop()
    if (lazyDue(s, now)) attempt();
    if (pending && now - oldest_unsaved > worst_loss) worst_loss = now - oldest_unsaved;   // a power cut now
  }
  bool powerOff() {   // main.cpp powerOffSave(): storeFlush(), then what the screen says (true: nothing is lost)
    if (s.unsaved) attempt();
    return !s.unsaved;
  }
  void run(uint32_t ms, uint32_t step = 10) {
    for (uint32_t t = 0; t < ms; t += step) {
      now += step;
      loopOnce();
    }
  }
};

static uint32_t rng = 12345;   // fixed seed: the same "random" streams every run
static uint32_t nextRand() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng;
}

// ---- tests

// A single change, then quiet: saved 5 s later, as before this change, and not before.
static void testQuietPeriod() {
  Device d;
  d.now = 1000;
  d.change();
  d.run(LAZY_QUIET_MS - 10);
  CHECK(d.attempts == 0 && d.s.unsaved);
  d.run(10);
  CHECK(d.attempts == 1 && d.attempt_at[0] == 1000 + LAZY_QUIET_MS);
  CHECK(!d.s.unsaved && d.s.completed == 1 && d.s.failed == 0);
  d.run(3600000, 1000);   // an hour of nothing: no attempt
  CHECK(d.attempts == 1);
}

// Changes closer together than 5 s for 10 minutes: the old rule saved only after the stream; now each change is on
// flash within 30 s, one attempt every 30 s (120 an hour), and the end of the stream is saved 5 s later.
static void testSteadyStream() {
  const uint32_t gaps[] = { 100, 1000, 2500, LAZY_QUIET_MS - 10 };
  for (uint32_t gap : gaps) {
    Device d;
    d.now = 50;
    for (uint32_t t = 0; t < 600000; t += gap) {
      d.change();
      d.run(gap);
    }
    uint32_t last_change = d.now - gap;
    CHECK(d.worst_loss <= LAZY_MAX_MS + 10);
    for (int i = 1; i < d.attempts; i++) CHECK(d.attempt_at[i] - d.attempt_at[i - 1] >= LAZY_MAX_MS);
    CHECK(d.attempts >= (int)(600000 / (LAZY_MAX_MS + gap + 10)) && d.attempts <= 600000 / LAZY_MAX_MS + 1);
    d.run(LAZY_QUIET_MS + 10);
    CHECK(!d.s.unsaved);
    CHECK(d.attempt_at[d.attempts - 1] <= last_change + LAZY_QUIET_MS + 10);
  }
}

// Random streams and loop steps: whatever the moment of a power cut, it loses at most LAZY_MAX_MS (plus one loop
// step) of changes, and two attempts are never less than LAZY_QUIET_MS apart (so at most 720 an hour).
static void testBoundAtAnyPowerCut() {
  for (int run = 0; run < 20; run++) {
    Device d;
    d.now = nextRand();   // anywhere on millis(), including across its wrap
    uint32_t max_step = 0;
    for (int n = 0; n < 1500; n++) {
      d.change();
      uint32_t gap = nextRand() % (run % 2 ? 7000 : 12000);
      while (gap) {
        uint32_t step = 1 + nextRand() % 25;
        if (step > gap) step = gap;
        if (step > max_step) max_step = step;
        d.now += step;
        gap -= step;
        d.loopOnce();
      }
    }
    CHECK(d.worst_loss <= LAZY_MAX_MS + max_step);
    for (int i = 1; i < d.attempts && i < 4096; i++) CHECK(d.attempt_at[i] - d.attempt_at[i - 1] >= LAZY_QUIET_MS);
  }
}

// A failed attempt leaves the changes unsaved (storeFlush() would still try), and the next attempt is 30 s later
// even while changes keep coming every second; then it completes.
static bool failFirst(int attempt) { return attempt != 0; }
static void testFailedSaveIsRetried() {
  Device d;
  d.result = failFirst;
  d.now = 7;
  d.change();
  d.run(LAZY_QUIET_MS);
  CHECK(d.attempts == 1 && d.s.unsaved && d.s.failing);
  CHECK(d.s.attempts == 1 && d.s.completed == 0 && d.s.failed == 1);
  uint32_t failed_at = d.attempt_at[0];
  for (int i = 0; i < 40; i++) {
    d.change();
    d.run(1000);
  }
  CHECK(d.attempts == 2 && d.attempt_at[1] == failed_at + LAZY_RETRY_MS);
  CHECK(d.s.completed == 1 && !d.s.failing);
  // back to the normal rule: the latest change since that save is saved 5 s after the last one (or 30 s after the
  // first), not at a retry time
  d.run(LAZY_MAX_MS);
  CHECK(!d.s.unsaved && d.attempts == 3 && d.attempt_at[2] <= d.attempt_at[1] + LAZY_MAX_MS + 10);
}

// Saving keeps failing (e.g. full flash): one attempt every 30 s, never more often, however busy the log is; the
// changes stay unsaved and the counters say so.
static bool never(int) { return false; }
static void testPersistentFailure() {
  Device d;
  d.result = never;
  d.now = 0xFFFF0000u;
  for (int i = 0; i < 600; i++) {   // 10 minutes, a change a second
    d.change();
    d.run(1000);
  }
  CHECK(d.s.unsaved && d.s.failing && d.s.completed == 0);
  CHECK(d.s.attempts == (uint32_t)d.attempts && d.s.failed == (uint32_t)d.attempts);
  CHECK(d.attempts >= 19 && d.attempts <= 20);
  for (int i = 2; i < d.attempts; i++) CHECK(d.attempt_at[i] - d.attempt_at[i - 1] == LAZY_RETRY_MS);
  d.run(3600000, 1000);   // quiet: still retried every 30 s
  CHECK(d.attempts >= 19 + 120 && d.attempts <= 20 + 121);
}

// Across millis()'s wrap (49.7 days): the quiet save and the 30 s ceiling still fire on time.
static void testMillisWrap() {
  Device d;
  d.now = 0xFFFFFFFFu - 2000;
  d.change();
  d.run(LAZY_QUIET_MS, 1);
  CHECK(d.attempts == 1 && d.attempt_at[0] == (uint32_t)(0xFFFFFFFFu - 2000 + LAZY_QUIET_MS));
  Device e;
  e.now = 0xFFFFFFFFu - 10000;
  for (int i = 0; i < 40; i++) {
    e.change();
    e.run(1000, 1);
  }
  CHECK(e.attempts >= 1 && e.attempt_at[0] == (uint32_t)(0xFFFFFFFFu - 10000 + LAZY_MAX_MS));
}

// The old rule kept "nothing pending" as a save time of 0: a change made when millis() + 5 s wrapped to exactly 0
// was never saved by the timer. A change at that moment is saved like any other.
static void testDueAtZero() {
  Device d;
  d.now = 0u - LAZY_QUIET_MS;
  d.change();
  d.run(LAZY_QUIET_MS + 10, 1);
  CHECK(d.attempts == 1 && d.attempt_at[0] == 0 && !d.s.unsaved);
}

// The power off's save: one attempt at once whenever a change is unsaved (also while a failed one waits for its
// retry), none otherwise, and it says "saved" only when everything is on flash: never after a failed attempt.
static void testPowerOffSave() {
  Device d;   // nothing changed (also: before the boot has loaded the log): no write at all
  CHECK(d.powerOff() && d.attempts == 0);
  d.now = 500;
  d.change();
  d.run(1000);   // before the quiet time
  CHECK(d.attempts == 0 && d.powerOff() && d.attempts == 1 && d.attempt_at[0] == 1500 && !d.pending);
  CHECK(d.powerOff() && d.attempts == 1);   // nothing left: no second write

  Device f;
  f.result = never;
  f.change();
  f.run(LAZY_QUIET_MS);   // failed once, the retry is 30 s away
  CHECK(f.attempts == 1 && f.s.failing);
  f.change();
  CHECK(!f.powerOff() && f.attempts == 2 && f.attempt_at[1] == f.now && f.pending);   // at once; and it says so

  Device g;
  g.result = failFirst;
  g.change();
  g.run(LAZY_QUIET_MS);
  CHECK(g.attempts == 1 && g.s.unsaved);
  CHECK(g.powerOff() && g.attempts == 2 && !g.pending);   // the retry, at once, completed
}

// Seeded streams with chosen results, a power off at a random moment: what it says always matches the flash.
static bool coin(int attempt) { return (nextRand() >> (attempt % 7)) & 1; }
static void testPowerOffSaysWhatIsOnFlash() {
  for (int run = 0; run < 300; run++) {
    Device d;
    d.result = coin;
    d.now = nextRand();
    int steps = (int)(nextRand() % 200);
    for (int i = 0; i < steps; i++) {
      if (nextRand() % 3 == 0) d.change();
      d.run(nextRand() % 8000, 100);
    }
    int before = d.attempts;
    bool unsaved = d.s.unsaved;
    bool saved = d.powerOff();
    CHECK(saved == !d.pending);                           // "saved" only with every change on flash
    CHECK(d.attempts == before + (unsaved ? 1 : 0));      // one attempt, and only when something was unsaved
  }
}

int main() {
  testQuietPeriod();
  testSteadyStream();
  testBoundAtAnyPowerCut();
  testFailedSaveIsRetried();
  testPersistentFailure();
  testMillisWrap();
  testDueAtZero();
  testPowerOffSave();
  testPowerOffSaysWhatIsOnFlash();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
