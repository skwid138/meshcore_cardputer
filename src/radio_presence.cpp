#include "radio_presence.h"

RadioState detectRadio(RadioProbe& hw) {
  bool cap = false;
  for (int i = 0; i < CAP_PROBE_TRIES && !cap; i++) cap = hw.capSwitchOn();
  // No expander: never start the radio, even if the chip answers (without the RF switch it would transmit at about
  // -15 dBm and hear little). The look for the chip only names the fault.
  if (!cap) return hw.chipAnswers() ? RADIO_CAP_FAULT : RADIO_NO_CAP;
  return hw.radioBegin() ? RADIO_READY : RADIO_INIT_FAILED;
}

bool RadioStatus::decide(RadioProbe& hw) {
  if (s != RADIO_STARTING) return false;
  s = detectRadio(hw);
  return true;
}

const char* radioStateText(RadioState s) {
  switch (s) {
    case RADIO_STARTING:    return "starting";
    case RADIO_READY:       return "ready";
    case RADIO_NO_CAP:      return "no LoRa Cap";
    case RADIO_CAP_FAULT:   return "LoRa Cap fault: its RF switch expander doesn't answer";
    case RADIO_INIT_FAILED: return "LoRa Cap radio failed to start";
  }
  return "?";
}
