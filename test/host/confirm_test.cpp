// Host tests for src/confirm.cpp (no Arduino, no hardware): ./test/host/run.sh
#include <stdio.h>

#include "../../src/confirm.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// The alert samples the keyboard every 10 ms. A script is a list of (keys, how many ms they are held).
struct Step { Keys keys; uint32_t ms; };

static Answer run(const Step* steps, int n, uint32_t start = 1000) {
  Confirm c;
  uint32_t t = start;
  confirmStart(c, t);
  for (int i = 0; i < n; i++) {
    for (uint32_t held = 0; held < steps[i].ms; held += 10, t += 10) {
      Answer a = confirmStep(c, steps[i].keys, t);
      if (a != ANSWER_WAIT) return a;
    }
  }
  return ANSWER_WAIT;
}

#define RUN(...) ([] { const Step s[] = { __VA_ARGS__ }; return run(s, sizeof(s) / sizeof(s[0])); }())

static const uint32_t SETTLE = CONFIRM_SETTLE_MS + 10;   // nothing held until the settle time is up (10 ms samples)

static void testTwoPresses() {
  // the question has been up a moment, then F, let go, F
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 120 }, { KEYS_NONE, 200 }, { KEYS_F, 50 }) == ANSWER_YES);
  // one press is not enough, however long it is held: the keyboard has no repeat here, and holding is one press
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 60000 }) == ANSWER_WAIT);
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 120 }, { KEYS_NONE, 60000 }) == ANSWER_WAIT);
}

static void testBeforeTheQuestion() {
  // F held from before the screen appeared (or queued in the keyboard during boot) is ignored until let go...
  CHECK(RUN({ KEYS_F, 3000 }) == ANSWER_WAIT);
  CHECK(RUN({ KEYS_F, 3000 }, { KEYS_NONE, 100 }, { KEYS_F, 100 }) == ANSWER_WAIT);   // ... so this is press one
  CHECK(RUN({ KEYS_F, 3000 }, { KEYS_NONE, 100 }, { KEYS_F, 100 }, { KEYS_NONE, 200 }, { KEYS_F, 50 }) ==
        ANSWER_YES);
  // presses replayed in the settle time (the TCA8418 queues up to 10 events from boot) never count
  CHECK(RUN({ KEYS_F, 60 }, { KEYS_NONE, 60 }, { KEYS_F, 60 }, { KEYS_NONE, 60 }, { KEYS_F, 60 }, { KEYS_NONE, 60 })
        == ANSWER_WAIT);
  // nor does any other key held or queued then: it doesn't answer no either
  CHECK(RUN({ KEYS_OTHER, 200 }, { KEYS_NONE, 200 }) == ANSWER_WAIT);
  CHECK(RUN({ KEYS_OTHER, 2000 }) == ANSWER_WAIT);
  // settled only once the settle time has passed with nothing held
  CHECK(RUN({ KEYS_NONE, SETTLE - 20 }, { KEYS_F, 100 }, { KEYS_NONE, 200 }, { KEYS_F, 100 }, { KEYS_NONE, 200 })
        == ANSWER_WAIT);
}

static void testOtherKeys() {
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_OTHER, 50 }) == ANSWER_NO);
  // F held, then Shift (or any other key) as well: no. A second "F" read from Shift+F must not count
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 100 }, { KEYS_OTHER, 50 }) == ANSWER_NO);
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 100 }, { KEYS_NONE, 200 }, { KEYS_OTHER, 50 }) == ANSWER_NO);
}

static void testBounce() {
  // a contact that bounces (down, up for a moment, down) is still one press
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 30 }, { KEYS_NONE, 10 }, { KEYS_F, 80 }, { KEYS_NONE, 300 }) ==
        ANSWER_WAIT);
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 30 }, { KEYS_NONE, CONFIRM_GAP_MS - 10 }, { KEYS_F, 80 }) ==
        ANSWER_WAIT);
  // let go for the full gap: a second press
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 30 }, { KEYS_NONE, CONFIRM_GAP_MS }, { KEYS_F, 10 }) == ANSWER_YES);
  // bounce on the first press, then a real second one
  CHECK(RUN({ KEYS_NONE, SETTLE }, { KEYS_F, 30 }, { KEYS_NONE, 10 }, { KEYS_F, 80 }, { KEYS_NONE, 300 },
            { KEYS_F, 50 }) == ANSWER_YES);
}

static void testArmedHint() {
  Confirm c;
  confirmStart(c, 0);
  CHECK(!confirmArmed(c));
  uint32_t t = 0;
  for (; t <= SETTLE; t += 10) confirmStep(c, KEYS_NONE, t);
  confirmStep(c, KEYS_F, t += 10);
  CHECK(!confirmArmed(c));   // F still down
  confirmStep(c, KEYS_NONE, t += 10);
  CHECK(confirmArmed(c));    // "press F again"
}

static void testClockWrap() {
  // millis() wraps after 49 days: the settle time and the gap must still hold across it
  const Step s[] = { { KEYS_NONE, SETTLE }, { KEYS_F, 100 }, { KEYS_NONE, 200 }, { KEYS_F, 50 } };
  CHECK(run(s, 4, 0xFFFFFFFFu - 300) == ANSWER_YES);
  const Step early[] = { { KEYS_F, 60 }, { KEYS_NONE, 60 }, { KEYS_F, 60 }, { KEYS_NONE, 60 } };
  CHECK(run(early, 4, 0xFFFFFFFFu - 100) == ANSWER_WAIT);
}

int main() {
  testTwoPresses();
  testBeforeTheQuestion();
  testOtherKeys();
  testBounce();
  testArmedHint();
  testClockWrap();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
