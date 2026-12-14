#pragma once
// Without a radio, the phone app still talks to MeshCore's companion engine over Bluetooth: contacts, channels,
// waiting messages, settings, the clock. Every command that would transmit is refused here, before it reaches the
// engine, with the protocol's own error reply, so the app shows a failure instead of "sent" and nothing is queued.
//
// Command codes are those of MeshCore's examples/companion_radio/MyMesh.cpp (#defines there, not in a header) at the
// commit pinned in platformio.ini. The list of commands served offline is closed: a command added by a newer engine
// is refused until it has been checked and added here.
//
// No Arduino here: the host tests check it (test/host/companion_gate_test.cpp).

#include <stddef.h>
#include <stdint.h>

// The reply to a refused command: RESP_CODE_ERR (1), ERR_CODE_BAD_STATE (4).
extern const uint8_t RADIO_REFUSAL[2];

// True: hand this frame from the app to the engine. False: answer RADIO_REFUSAL instead (no radio, and it would
// transmit or isn't known to be local). With the radio ready everything passes, as before.
bool companionPass(bool radio_ready, const uint8_t* frame, size_t len);

// The gate on the app's link (a BaseSerialInterface in main.cpp, a fake in the host tests): reads one frame from the
// app and returns its length for the engine, or answers RADIO_REFUSAL and returns 0, so the engine never sees it.
template <class Link> size_t gateRecvFrame(Link& link, bool radio_ready, uint8_t dest[]) {
  size_t len = link.checkRecvFrame(dest);
  if (companionPass(radio_ready, dest, len)) return len;
  link.writeFrame(RADIO_REFUSAL, sizeof(RADIO_REFUSAL));
  return 0;
}
