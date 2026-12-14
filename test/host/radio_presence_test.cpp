// Host tests for src/radio_presence.cpp (no Arduino, no hardware): ./test/host/run.sh
#include <stdio.h>
#include <string.h>

#include "../../src/radio_presence.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// A scripted board: the expander answers from try number `cap_from` on (1-based, 0 = never), the chip answers the
// bounded look or not, the full init succeeds or not. It records how often, and in which order, each step ran.
struct FakeProbe : RadioProbe {
  int cap_from;
  bool chip, init;
  int cap_calls = 0, chip_calls = 0, init_calls = 0;
  char order[16] = {};   // c = capSwitchOn, p = chipAnswers, i = radioBegin
  int n = 0;

  FakeProbe(int cap_from, bool chip, bool init) : cap_from(cap_from), chip(chip), init(init) { }
  void note(char c) { if (n < (int)sizeof(order) - 1) order[n++] = c; }
  bool capSwitchOn() override { note('c'); return cap_from > 0 && ++cap_calls >= cap_from; }
  bool chipAnswers() override { note('p'); chip_calls++; return chip; }
  bool radioBegin() override { note('i'); init_calls++; return init; }
};

static void testCapFittedAndWorking() {
  FakeProbe hw(1, true, true);
  CHECK(detectRadio(hw) == RADIO_READY);
  CHECK(strcmp(hw.order, "ci") == 0);   // one expander read, then the full init; no extra look for the chip
}

static void testNoCapSkipsTheSlowProbe() {
  // the case this change is for: nothing answers, so RadioLib's ~10 s search never runs
  FakeProbe hw(0, false, true);
  CHECK(detectRadio(hw) == RADIO_NO_CAP);
  CHECK(hw.init_calls == 0);
  CHECK(strcmp(hw.order, "cccp") == 0);   // CAP_PROBE_TRIES expander reads, then one bounded look
}

static void testExpanderMissedOnceStillStarts() {
  // a missed I2C read is retried: a fitted Cap must not lose its radio to one glitch
  FakeProbe second(2, true, true);
  CHECK(detectRadio(second) == RADIO_READY);
  CHECK(strcmp(second.order, "cci") == 0);

  FakeProbe last(CAP_PROBE_TRIES, true, true);
  CHECK(detectRadio(last) == RADIO_READY);
  CHECK(last.chip_calls == 0 && last.init_calls == 1);
}

static void testSilentExpanderWithChipIsAFault() {
  // a false negative: the Cap is fitted (the SX1262 answers) but its expander doesn't, so the RF switch can't be
  // powered. Named as a fault, not "no Cap", and the radio still stays off.
  FakeProbe hw(0, true, true);
  CHECK(detectRadio(hw) == RADIO_CAP_FAULT);
  CHECK(hw.init_calls == 0);
  CHECK(hw.chip_calls == 1);
}

static void testExpanderFoundButRadioFails() {
  // attached but faulty: the full init runs (as before this change) and fails; no extra look for the chip
  FakeProbe hw(1, false, false);
  CHECK(detectRadio(hw) == RADIO_INIT_FAILED);
  CHECK(strcmp(hw.order, "ci") == 0);

  FakeProbe answers(1, true, false);   // the chip answered the quick look elsewhere but init failed: still a failure
  CHECK(detectRadio(answers) == RADIO_INIT_FAILED);
}

static void testEveryCombination() {
  // ready only when the expander answered and the full init succeeded; the full init only after the expander
  // answered; the bounded look only after every expander try failed
  for (int cap_from = 0; cap_from <= CAP_PROBE_TRIES + 1; cap_from++) {
    for (int chip = 0; chip < 2; chip++) {
      for (int init = 0; init < 2; init++) {
        FakeProbe hw(cap_from, chip, init);
        RadioState s = detectRadio(hw);
        bool cap = cap_from >= 1 && cap_from <= CAP_PROBE_TRIES;
        RadioState want = cap ? (init ? RADIO_READY : RADIO_INIT_FAILED) : (chip ? RADIO_CAP_FAULT : RADIO_NO_CAP);
        CHECK(s == want);
        CHECK(hw.init_calls == (cap ? 1 : 0));
        CHECK(hw.chip_calls == (cap ? 0 : 1));
        int cap_reads = 0;
        for (int i = 0; i < hw.n; i++) cap_reads += hw.order[i] == 'c';
        CHECK(cap_reads == (cap ? cap_from : CAP_PROBE_TRIES));
        CHECK(hw.order[hw.n - 1] == (cap ? 'i' : 'p'));   // the deciding step comes last
        CHECK(s != RADIO_STARTING);
      }
    }
  }
}

static void testStatusIsDecidedOnce() {
  RadioStatus st;
  CHECK(st.state() == RADIO_STARTING);
  CHECK(!st.ready());   // not ready while starting

  FakeProbe none(0, false, false);
  CHECK(st.decide(none));
  CHECK(st.state() == RADIO_NO_CAP && !st.ready());

  // a later decision (as if the Cap appeared after boot) neither touches the hardware nor turns the radio on
  FakeProbe now_fitted(1, true, true);
  CHECK(!st.decide(now_fitted));
  CHECK(now_fitted.n == 0);
  CHECK(st.state() == RADIO_NO_CAP && !st.ready());
}

static void testStatusReadyOnlyAfterInit() {
  RadioStatus ok;
  FakeProbe good(1, true, true);
  CHECK(ok.decide(good));
  CHECK(ok.ready() && ok.state() == RADIO_READY);
  FakeProbe broken(0, false, false);   // and a ready radio stays ready: no second probe
  CHECK(!ok.decide(broken));
  CHECK(broken.n == 0 && ok.ready());

  RadioStatus fault, failed;
  FakeProbe f(0, true, true), g(1, true, false);
  fault.decide(f);
  failed.decide(g);
  CHECK(!fault.ready() && fault.state() == RADIO_CAP_FAULT);
  CHECK(!failed.ready() && failed.state() == RADIO_INIT_FAILED);
}

static void testTexts() {
  const RadioState all[] = { RADIO_STARTING, RADIO_READY, RADIO_NO_CAP, RADIO_CAP_FAULT, RADIO_INIT_FAILED };
  for (RadioState a : all) {
    CHECK(radioStateText(a)[0] != 0);
    CHECK(strcmp(radioStateText(a), "?") != 0);
    for (RadioState b : all) CHECK(a == b || strcmp(radioStateText(a), radioStateText(b)) != 0);
  }
  CHECK(strcmp(radioStateText((RadioState)99), "?") == 0);
}

int main() {
  testCapFittedAndWorking();
  testNoCapSkipsTheSlowProbe();
  testExpanderMissedOnceStillStarts();
  testSilentExpanderWithChipIsAFault();
  testExpanderFoundButRadioFails();
  testEveryCombination();
  testStatusIsDecidedOnce();
  testStatusReadyOnlyAfterInit();
  testTexts();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
