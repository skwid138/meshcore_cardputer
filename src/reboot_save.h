#pragma once
// Reboots MeshCore's companion engine makes on request, seen early enough to save the message log first (it is
// saved lazily, store.cpp). The engine reboots at once from two places (examples/companion_radio/MyMesh.cpp at the
// pinned MeshCore):
//   - the phone app's reboot command (handleCmdFrame, CMD_REBOOT: the engine saves its own pending contacts, then
//     board.reboot()). It is seen on the engine's link to the app (RebootSaveLink below).
//   - the CLI command "reboot" (handleCommand), from the app's command line (CMD_RUN_CLI_COMMAND) or a contact allowed
//     remote CLI. The engine asks the board's CLI hook (MainBoard::handleCommand) first. (Its rescue CLI would go
//     through the same hook, but only MeshCore's own UITask enters it, which this firmware doesn't build.)
// The factory reset is left alone: the engine erases the data partition and then reboots, and a save in between
// would write the message history back. No Arduino here, so it is tested on the host (test/host).

#include <stddef.h>
#include <stdint.h>

#define APP_CMD_REBOOT  19   // CMD_REBOOT: [19]"reboot"

// True when the engine reboots on this frame from the app. frame is the engine's receive buffer, which has room for
// a whole frame (MAX_FRAME_SIZE): like the engine, this reads the first 7 bytes whatever len is (at least 1), so it
// agrees with the engine even when a short frame leaves part of an earlier one behind.
bool rebootFrame(const uint8_t* frame, size_t len);

// True when the engine reboots on this CLI command, as it passes it to the board's CLI hook (leading spaces and an
// "xx|" reply prefix already removed).
bool rebootCommand(const char* command);

// The engine's link to the app (MeshCore's BaseSerialInterface; a fake one in host tests), passed through unchanged:
// no frame is added, held back or altered, and every call returns what the app's link returned. A reboot command is
// handed to the engine only after before_reboot() has returned.
template <class Link> class RebootSaveLink : public Link {
  Link& app;
  void (*before_reboot)();

public:
  RebootSaveLink(Link& link, void (*save)()) : app(link), before_reboot(save) { }
  void enable() override { app.enable(); }
  void disable() override { app.disable(); }
  bool isEnabled() const override { return app.isEnabled(); }
  bool isConnected() const override { return app.isConnected(); }
  void loop() override { app.loop(); }
  bool isWriteBusy() const override { return app.isWriteBusy(); }
  size_t writeFrame(const uint8_t src[], size_t len) override { return app.writeFrame(src, len); }
  size_t checkRecvFrame(uint8_t dest[]) override {
    size_t len = app.checkRecvFrame(dest);
    if (rebootFrame(dest, len)) before_reboot();
    return len;
  }
};
