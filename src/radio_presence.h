#pragma once
// Is the Cap LoRa-1262 fitted, and did its radio start? Decided once at boot, before the mesh starts.
//
// Without the Cap, RadioLib's chip search alone takes ~10 s (10 resets, each with a 1 s standby window). The Cap's
// I/O expander (PI4IOE5V6408 at 0x43, which also powers the antenna RF switch) answers on I2C within a millisecond,
// so it decides first: only when it answers does the full radio init run. When it doesn't, one bounded look for the
// SX1262 tells "no Cap" from "Cap fitted but its expander is silent"; the radio stays off in both cases.
//
// No Arduino here: the hardware steps sit behind RadioProbe (target.cpp) so the host tests can fake them.

#include <stdint.h>

enum RadioState : uint8_t {
  RADIO_STARTING,      // not decided yet
  RADIO_READY,         // the SX1262 initialized: the only state in which the radio is used
  RADIO_NO_CAP,        // neither the Cap's I/O expander nor its SX1262 answered: no Cap fitted
  RADIO_CAP_FAULT,     // the SX1262 answered but the I/O expander didn't (or refused a write): no RF switch
  RADIO_INIT_FAILED,   // the I/O expander answered but the SX1262 didn't initialize
};

#define CAP_PROBE_TRIES 3   // one missed I2C read mustn't turn the radio off

class RadioProbe {   // the hardware steps (target.cpp)
public:
  virtual bool capSwitchOn() = 0;   // the Cap's I/O expander answered and now powers the RF switch
  virtual bool chipAnswers() = 0;   // one bounded look for the SX1262 (tens of ms, no RadioLib retries)
  virtual bool radioBegin() = 0;    // RadioLib's full init: up to ~10 s when the chip doesn't answer
};

RadioState detectRadio(RadioProbe& hw);

// This boot's radio state: decided once, then fixed. The Cap can't be hot-plugged (power off to fit it), so nothing
// turns a missing radio on later, and nothing can be left waiting for a radio that appears after boot.
class RadioStatus {
  RadioState s = RADIO_STARTING;
public:
  bool decide(RadioProbe& hw);   // runs detectRadio(); false, without touching the hardware, once decided
  RadioState state() const { return s; }
  bool ready() const { return s == RADIO_READY; }
};

const char* radioStateText(RadioState s);   // for the serial log, e.g. "no LoRa Cap"
