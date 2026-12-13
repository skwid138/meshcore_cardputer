// Host tests for src/reboot_save.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// The app (a fake link) talks to a fake companion engine through the real RebootSaveLink. The engine is MeshCore's
// examples/companion_radio/MyMesh.cpp at the pinned commit, reduced to how it reads a frame (checkSerialInterface),
// the conditions of the two commands that end in a reboot (handleCmdFrame: CMD_REBOOT, CMD_FACTORY_RESET), and how
// its CLI reaches the board's hook and then "reboot" (handleCommand). Those conditions are copied verbatim, so these
// tests check that a save happens exactly when the engine reboots, and never for a factory reset.

#include <stdio.h>
#include <string.h>

#include "../../src/reboot_save.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// ---- MeshCore's BaseSerialInterface (src/helpers/BaseSerialInterface.h), its virtual calls only

#define MAX_FRAME_SIZE 176
class BaseSerialInterface {
protected:
  BaseSerialInterface() { }
public:
  virtual void enable() = 0;
  virtual void disable() = 0;
  virtual bool isEnabled() const = 0;
  virtual bool isConnected() const = 0;
  virtual void loop() { }
  virtual bool isWriteBusy() const = 0;
  virtual size_t writeFrame(const uint8_t src[], size_t len) = 0;
  virtual size_t checkRecvFrame(uint8_t dest[]) = 0;
  virtual ~BaseSerialInterface() { }
};

// The app's end: frames queued to arrive, and what the engine wrote back. Each call is counted.
struct FakeApp : BaseSerialInterface {
  uint8_t in[8][MAX_FRAME_SIZE];
  size_t in_len[8];
  int in_count = 0, in_next = 0;
  uint8_t out[MAX_FRAME_SIZE];
  size_t out_len = 0;
  bool enabled = false, connected = true, busy = false;
  int calls = 0;
  size_t write_result = 0;

  void send(const uint8_t* frame, size_t len) {
    memcpy(in[in_count], frame, len);
    in_len[in_count++] = len;
  }
  void enable() override { calls++; enabled = true; }
  void disable() override { calls++; enabled = false; }
  bool isEnabled() const override { return enabled; }
  bool isConnected() const override { return connected; }
  void loop() override { calls++; }
  bool isWriteBusy() const override { return busy; }
  size_t writeFrame(const uint8_t src[], size_t len) override {
    calls++;
    memcpy(out, src, len);
    out_len = len;
    return write_result;
  }
  size_t checkRecvFrame(uint8_t dest[]) override {
    calls++;
    if (in_next == in_count) return 0;
    memcpy(dest, in[in_next], in_len[in_next]);
    return in_len[in_next++];
  }
};

// ---- the save, and the engine

static int saves;
static void save() { saves++; }

// The board's CLI hook, as main.cpp implements it (CardputerBoard::handleCommand).
static bool boardHandleCommand(const char* command) {
  if (rebootCommand(command)) save();
  return false;
}

struct FakeEngine {
  uint8_t cmd_frame[MAX_FRAME_SIZE + 1] = {};   // MyMesh.h: one buffer, reused for every frame
  bool rebooted = false, formatted = false;
  int saves_at_reboot = -1;

  void reboot() { rebooted = true; saves_at_reboot = saves; }

  // MyMesh::handleCommand: the CLI, as far as "reboot".
  bool handleCommand(const char* command) {
    while (*command == ' ') command++; // skip leading spaces
    char reply[8];
    if (strlen(command) > 4 && command[2] == '|') { // optional prefix (for companion radio CLI)
      memcpy(reply, command, 3);
      command += 3;
    }
    if (boardHandleCommand(command)) return true;   // hook for variant-specific CLI processing
    if (strcmp(command, "reboot") == 0) {
      reboot();
      return true;
    }
    return false;
  }

  // MyMesh::handleCmdFrame, its two reboots (and the CLI command, which is how the app reaches handleCommand).
  void handleCmdFrame(size_t len) {
    if (cmd_frame[0] == 19 /* CMD_REBOOT */ && memcmp(&cmd_frame[1], "reboot", 6) == 0) {
      reboot();
    } else if (cmd_frame[0] == 51 /* CMD_FACTORY_RESET */ && memcmp(&cmd_frame[1], "reset", 5) == 0) {
      formatted = true;
      reboot();
    } else if (cmd_frame[0] == 66 /* CMD_RUN_CLI_COMMAND */ && len >= 3) {
      char* text = (char*)&cmd_frame[1];
      text[len - 1] = 0;
      handleCommand(text);
    }
  }

  // MyMesh::checkSerialInterface
  void checkSerialInterface(BaseSerialInterface& serial) {
    size_t len = serial.checkRecvFrame(cmd_frame);
    if (len > 0) handleCmdFrame(len);
  }
};

// One frame from the app through the real link into a fresh engine.
static void deliver(const uint8_t* frame, size_t len, FakeEngine& engine) {
  FakeApp app;
  RebootSaveLink<BaseSerialInterface> link(app, save);
  app.send(frame, len);
  engine.checkSerialInterface(link);
}

// ---- tests

static void testAppRebootSavesFirst() {
  saves = 0;
  FakeEngine engine;
  const uint8_t frame[] = { 19, 'r', 'e', 'b', 'o', 'o', 't' };
  deliver(frame, sizeof(frame), engine);
  CHECK(engine.rebooted);
  CHECK(saves == 1);
  CHECK(engine.saves_at_reboot == 1);   // saved before the engine handled the command
}

// A save for every frame the engine reboots on, and for no other: each command code, with payloads that spell the
// reboot and factory reset words, and every length.
static void testSavesExactlyWhenTheEngineReboots() {
  const char* payloads[] = { "reboot", "rebooT", "reboo", "reset", "", "reboot and more", "xreboot" };
  for (int cmd = 0; cmd < 256; cmd++) {
    for (const char* p : payloads) {
      uint8_t frame[MAX_FRAME_SIZE] = {};
      frame[0] = (uint8_t)cmd;
      memcpy(&frame[1], p, strlen(p));
      for (size_t len = 1; len <= strlen(p) + 2; len++) {
        saves = 0;
        FakeEngine engine;
        deliver(frame, len, engine);
        CHECK(saves == (engine.rebooted && !engine.formatted ? 1 : 0));
        if (cmd == 19 && strcmp(p, "reboot") == 0 && len >= 7) CHECK(engine.rebooted && saves == 1);
      }
    }
  }
}

static void testFactoryResetNeverSaves() {
  saves = 0;
  FakeEngine engine;
  const uint8_t frame[] = { 51, 'r', 'e', 's', 'e', 't' };
  deliver(frame, sizeof(frame), engine);
  CHECK(engine.formatted && engine.rebooted);
  CHECK(saves == 0);
}

// The engine checks the reboot word in its buffer without the frame's length: a 1-byte reboot command after a
// frame that left "reboot" at bytes 1-6 (here the app setting the node name) reboots it, so it is saved too. And
// nothing read (length 0) is no command, whatever the buffer holds.
static void testLeftoverBytes() {
  FakeApp app;
  RebootSaveLink<BaseSerialInterface> link(app, save);
  FakeEngine engine;
  const uint8_t set_name[] = { 8 /* CMD_SET_ADVERT_NAME */, 'r', 'e', 'b', 'o', 'o', 't', 'e', 'r' };
  const uint8_t bare[] = { 19 };
  saves = 0;
  app.send(set_name, sizeof(set_name));
  engine.checkSerialInterface(link);
  CHECK(!engine.rebooted && saves == 0);
  engine.checkSerialInterface(link);   // nothing waiting
  CHECK(!engine.rebooted && saves == 0);
  app.send(bare, sizeof(bare));
  engine.checkSerialInterface(link);
  CHECK(engine.rebooted && engine.saves_at_reboot == 1);

  uint8_t buf[MAX_FRAME_SIZE + 1] = { 19, 'r', 'e', 'b', 'o', 'o', 't' };
  CHECK(!rebootFrame(buf, 0));
  CHECK(rebootFrame(buf, 1) && rebootFrame(buf, 7) && rebootFrame(buf, MAX_FRAME_SIZE));
}

// The CLI: the app's command line, a remote admin and the rescue CLI all reach the board's hook the same way.
static void testCliReboot() {
  const char* cmds[] = { "reboot", " reboot", "   reboot", "ab|reboot", " ab|reboot", "reboot ", "Reboot", "reboot now",
                         "rebo", "poweroff", "shutdown", "get radio", "", "ab|", "re|boot", "|reboot", "rebootx" };
  for (const char* c : cmds) {
    saves = 0;
    FakeEngine engine;
    char text[32];
    strcpy(text, c);
    engine.handleCommand(text);
    CHECK(saves == (engine.rebooted ? 1 : 0));
    CHECK(engine.saves_at_reboot == (engine.rebooted ? 1 : -1));
  }
  // and through the app's CLI command frame
  saves = 0;
  FakeEngine engine;
  const uint8_t frame[] = { 66, 'r', 'e', 'b', 'o', 'o', 't' };
  deliver(frame, sizeof(frame), engine);
  CHECK(engine.rebooted && engine.saves_at_reboot == 1 && saves == 1);
}

// Every call reaches the app's link and returns its result; frames go both ways unchanged.
static void testPassThrough() {
  FakeApp app;
  RebootSaveLink<BaseSerialInterface> link(app, save);
  BaseSerialInterface& engine_side = link;
  saves = 0;
  engine_side.enable();
  CHECK(app.enabled && engine_side.isEnabled());
  engine_side.disable();
  CHECK(!app.enabled && !engine_side.isEnabled());
  app.connected = false;
  CHECK(!engine_side.isConnected());
  app.connected = true;
  CHECK(engine_side.isConnected());
  app.busy = true;
  CHECK(engine_side.isWriteBusy());
  app.busy = false;
  CHECK(!engine_side.isWriteBusy());
  engine_side.loop();
  const uint8_t reply[] = { 0, 1, 2, 3 };
  app.write_result = 0;   // e.g. Bluetooth off
  CHECK(engine_side.writeFrame(reply, sizeof(reply)) == 0);
  app.write_result = sizeof(reply);
  CHECK(engine_side.writeFrame(reply, sizeof(reply)) == sizeof(reply));
  CHECK(app.out_len == sizeof(reply) && memcmp(app.out, reply, sizeof(reply)) == 0);
  const uint8_t reboot[] = { 19, 'r', 'e', 'b', 'o', 'o', 't' };
  app.send(reboot, sizeof(reboot));
  uint8_t got[MAX_FRAME_SIZE + 1];
  CHECK(engine_side.checkRecvFrame(got) == sizeof(reboot) && memcmp(got, reboot, sizeof(reboot)) == 0);
  CHECK(engine_side.checkRecvFrame(got) == 0);
  CHECK(app.calls == 7);   // enable, disable, loop, 2 writes, 2 reads
  CHECK(saves == 1);
}

int main() {
  testAppRebootSavesFirst();
  testSavesExactlyWhenTheEngineReboots();
  testFactoryResetNeverSaves();
  testLeftoverBytes();
  testCliReboot();
  testPassThrough();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
