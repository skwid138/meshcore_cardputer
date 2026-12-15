#pragma once
// "F twice" for destructive storage decisions at boot: two separate presses, made after the question appeared. No
// Arduino here, so it is tested on the host (test/host); ui.cpp samples the keys.
//
// - Keys held, or pressed while booting, don't count: the keyboard (TCA8418) queues presses from boot and replays
//   them one per update, so nothing counts until CONFIRM_SETTLE_MS have passed and every key has been let go.
// - Holding F is one press, and so is a re-press within CONFIRM_GAP_MS of letting go (a bouncing contact).
// - Any other key, Shift included (Shift+F would read as a new "F"), or G0 answers no.

#include <stdint.h>

#define CONFIRM_SETTLE_MS 500
#define CONFIRM_GAP_MS    100

enum Keys { KEYS_NONE, KEYS_F, KEYS_OTHER };   // held right now: nothing, F alone, anything else
enum Answer { ANSWER_WAIT, ANSWER_YES, ANSWER_NO };

struct Confirm { uint8_t stage; uint32_t at; };

void confirmStart(Confirm& c, uint32_t now);              // when the question is drawn
Answer confirmStep(Confirm& c, Keys keys, uint32_t now);   // every sample
bool confirmArmed(const Confirm& c);                       // F pressed once and let go: "press F again"
