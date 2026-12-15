#include "confirm.h"

enum { SETTLING, READY, FIRST_DOWN, ARMED };

void confirmStart(Confirm& c, uint32_t now) {
  c.stage = SETTLING;
  c.at = now;
}

bool confirmArmed(const Confirm& c) { return c.stage == ARMED; }

Answer confirmStep(Confirm& c, Keys keys, uint32_t now) {
  switch (c.stage) {
    case SETTLING:   // queued presses replay and held keys stay down: none of it is an answer
      if (now - c.at >= CONFIRM_SETTLE_MS && keys == KEYS_NONE) c.stage = READY;
      return ANSWER_WAIT;
    case READY:
      if (keys == KEYS_OTHER) return ANSWER_NO;
      if (keys == KEYS_F) c.stage = FIRST_DOWN;
      return ANSWER_WAIT;
    case FIRST_DOWN:   // held: still the first press
      if (keys == KEYS_OTHER) return ANSWER_NO;
      if (keys == KEYS_NONE) {
        c.stage = ARMED;
        c.at = now;
      }
      return ANSWER_WAIT;
    default:   // ARMED: F was let go
      if (keys == KEYS_OTHER) return ANSWER_NO;
      if (keys == KEYS_F) {
        if (now - c.at >= CONFIRM_GAP_MS) return ANSWER_YES;
        c.stage = FIRST_DOWN;   // back down at once: the same press, bouncing
      }
      return ANSWER_WAIT;
  }
}
