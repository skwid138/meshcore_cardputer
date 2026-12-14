// Host tests for src/companion_gate.cpp (no Arduino, no hardware): ./test/host/run.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fstream>
#include <regex>
#include <sstream>
#include <string>

#include "../../src/companion_gate.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// The pinned engine's commands (examples/companion_radio/MyMesh.cpp), by what their handler does.
// Transmitting: the handler calls a send (sendMessage, sendGroupMessage, sendFloodScoped, sendZeroHop, ...).
struct Cmd { int code; const char* name; };
static const Cmd TRANSMITTING[] = {
  { 2, "CMD_SEND_TXT_MSG" }, { 3, "CMD_SEND_CHANNEL_TXT_MSG" }, { 7, "CMD_SEND_SELF_ADVERT" },
  { 16, "CMD_SHARE_CONTACT" }, { 25, "CMD_SEND_RAW_DATA" }, { 26, "CMD_SEND_LOGIN" },
  { 27, "CMD_SEND_STATUS_REQ" }, { 36, "CMD_SEND_TRACE_PATH" }, { 50, "CMD_SEND_BINARY_REQ" },
  { 52, "CMD_SEND_PATH_DISCOVERY_REQ" }, { 55, "CMD_SEND_CONTROL_DATA" }, { 57, "CMD_SEND_ANON_REQ" },
  { 62, "CMD_SEND_CHANNEL_DATA" }, { 65, "CMD_SEND_RAW_PACKET" },
};
static const Cmd LOCAL[] = {
  { 1, "CMD_APP_START" }, { 4, "CMD_GET_CONTACTS" }, { 5, "CMD_GET_DEVICE_TIME" }, { 6, "CMD_SET_DEVICE_TIME" },
  { 8, "CMD_SET_ADVERT_NAME" }, { 9, "CMD_ADD_UPDATE_CONTACT" }, { 10, "CMD_SYNC_NEXT_MESSAGE" },
  { 11, "CMD_SET_RADIO_PARAMS" }, { 12, "CMD_SET_RADIO_TX_POWER" }, { 13, "CMD_RESET_PATH" },
  { 14, "CMD_SET_ADVERT_LATLON" }, { 15, "CMD_REMOVE_CONTACT" }, { 17, "CMD_EXPORT_CONTACT" },
  { 18, "CMD_IMPORT_CONTACT" }, { 19, "CMD_REBOOT" }, { 20, "CMD_GET_BATT_AND_STORAGE" },
  { 21, "CMD_SET_TUNING_PARAMS" }, { 22, "CMD_DEVICE_QUERY" }, { 23, "CMD_EXPORT_PRIVATE_KEY" },
  { 24, "CMD_IMPORT_PRIVATE_KEY" }, { 28, "CMD_HAS_CONNECTION" }, { 29, "CMD_LOGOUT" },
  { 30, "CMD_GET_CONTACT_BY_KEY" }, { 31, "CMD_GET_CHANNEL" }, { 32, "CMD_SET_CHANNEL" }, { 33, "CMD_SIGN_START" },
  { 34, "CMD_SIGN_DATA" }, { 35, "CMD_SIGN_FINISH" }, { 37, "CMD_SET_DEVICE_PIN" }, { 38, "CMD_SET_OTHER_PARAMS" },
  { 40, "CMD_GET_CUSTOM_VARS" }, { 41, "CMD_SET_CUSTOM_VAR" }, { 42, "CMD_GET_ADVERT_PATH" },
  { 43, "CMD_GET_TUNING_PARAMS" }, { 51, "CMD_FACTORY_RESET" }, { 54, "CMD_SET_FLOOD_SCOPE_KEY" },
  { 56, "CMD_GET_STATS" }, { 58, "CMD_SET_AUTOADD_CONFIG" }, { 59, "CMD_GET_AUTOADD_CONFIG" },
  { 60, "CMD_GET_ALLOWED_REPEAT_FREQ" }, { 61, "CMD_SET_PATH_HASH_MODE" }, { 63, "CMD_SET_DEFAULT_FLOOD_SCOPE" },
  { 64, "CMD_GET_DEFAULT_FLOOD_SCOPE" }, { 66, "CMD_RUN_CLI_COMMAND" },
};
#define TELEMETRY_REQ 39   // CMD_SEND_TELEMETRY_REQ: local with 4 bytes (our own), transmitting with a contact's key
#define COUNT(a) (int)(sizeof(a) / sizeof(a[0]))

static const Cmd* find(const Cmd* list, int n, int code, const char* name = NULL) {
  for (int i = 0; i < n; i++)
    if (name ? strcmp(list[i].name, name) == 0 : list[i].code == code) return &list[i];
  return NULL;
}
static bool in(const Cmd* list, int n, int code) { return find(list, n, code) != NULL; }

static bool pass(bool ready, uint8_t cmd, size_t len) {
  uint8_t frame[176] = { cmd };
  return companionPass(ready, frame, len);
}

static void testTheEngineIsCovered() {
  // every command the pinned engine defines is classified once: 14 + 44 + telemetry = 59
  CHECK(COUNT(TRANSMITTING) + COUNT(LOCAL) + 1 == 59);
  for (int i = 0; i < COUNT(TRANSMITTING); i++) {
    CHECK(!in(LOCAL, COUNT(LOCAL), TRANSMITTING[i].code));
    CHECK(TRANSMITTING[i].code != TELEMETRY_REQ);
  }
  CHECK(!in(LOCAL, COUNT(LOCAL), TELEMETRY_REQ));
}

static void testWithRadioEverythingPasses() {
  // the gate changes nothing while the radio works: every code, every length
  for (int cmd = 0; cmd < 256; cmd++)
    for (size_t len = 1; len <= 176; len += 35) CHECK(pass(true, (uint8_t)cmd, len));
}

static void testTransmittingCommandsRefused() {
  for (int i = 0; i < COUNT(TRANSMITTING); i++) {
    uint8_t cmd = (uint8_t)TRANSMITTING[i].code;
    for (size_t len = 1; len <= 176; len++) CHECK(!pass(false, cmd, len));
  }
}

static void testLocalCommandsServed() {
  for (int i = 0; i < COUNT(LOCAL); i++)
    for (size_t len = 1; len <= 176; len += 7) CHECK(pass(false, (uint8_t)LOCAL[i].code, len));
}

static void testTelemetryOnlyForOurselves() {
  CHECK(pass(false, TELEMETRY_REQ, 4));        // [39, 0, 0, 0]: our own battery and sensors
  CHECK(!pass(false, TELEMETRY_REQ, 4 + 32));  // a contact's: transmits
  CHECK(!pass(false, TELEMETRY_REQ, 100));
  CHECK(!pass(false, TELEMETRY_REQ, 1));       // other lengths: not served offline either
  CHECK(!pass(false, TELEMETRY_REQ, 5));
  CHECK(pass(true, TELEMETRY_REQ, 4 + 32));    // with a radio: as before
}

static void testUnknownCommandsRefused() {
  // closed list: anything else (a newer engine's command, garbage) is refused without a radio
  for (int cmd = 0; cmd < 256; cmd++) {
    bool listed = in(LOCAL, COUNT(LOCAL), cmd) || cmd == TELEMETRY_REQ;
    if (!listed) CHECK(!pass(false, (uint8_t)cmd, 2));
  }
}

static void testEmptyFrameIsNotACommand() {
  CHECK(companionPass(false, NULL, 0));   // nothing received: nothing to answer
}

// The app's link: frames the app sent, and what we wrote back.
struct FakeLink {
  uint8_t in[4][176];
  size_t in_len[4];
  int n_in = 0, next = 0;
  uint8_t out[4][176];
  size_t out_len[4];
  int n_out = 0;

  void send(const uint8_t* f, size_t len) { memcpy(in[n_in], f, len); in_len[n_in++] = len; }
  size_t checkRecvFrame(uint8_t dest[]) {
    if (next == n_in) return 0;
    memcpy(dest, in[next], in_len[next]);
    return in_len[next++];
  }
  size_t writeFrame(const uint8_t src[], size_t len) {
    memcpy(out[n_out], src, len);
    out_len[n_out++] = len;
    return len;
  }
};

static void testGateOnTheLink() {
  const uint8_t txt[] = { 2, 0, 0, 1, 2, 3, 4, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 'h', 'i' };   // CMD_SEND_TXT_MSG
  const uint8_t sync[] = { 10 };                                                                 // CMD_SYNC_NEXT_MESSAGE
  uint8_t dest[176];

  FakeLink offline;
  offline.send(txt, sizeof(txt));
  offline.send(sync, sizeof(sync));
  CHECK(gateRecvFrame(offline, false, dest) == 0);   // the engine sees no command...
  CHECK(offline.n_out == 1 && offline.out_len[0] == 2);   // ...and the app gets the error reply, once
  CHECK(memcmp(offline.out[0], RADIO_REFUSAL, 2) == 0);
  CHECK(gateRecvFrame(offline, false, dest) == 1 && dest[0] == 10);   // the next, local, command goes through
  CHECK(offline.n_out == 1);
  CHECK(gateRecvFrame(offline, false, dest) == 0 && offline.n_out == 1);   // nothing waiting: nothing written

  FakeLink online;
  online.send(txt, sizeof(txt));
  CHECK(gateRecvFrame(online, true, dest) == sizeof(txt));   // with a radio: untouched, as before
  CHECK(memcmp(dest, txt, sizeof(txt)) == 0);
  CHECK(online.n_out == 0);
}

static void testRefusalIsAnErrorReply() {
  CHECK(sizeof(RADIO_REFUSAL) == 2);
  CHECK(RADIO_REFUSAL[0] == 1);   // RESP_CODE_ERR: what the app gets for any failed command
  CHECK(RADIO_REFUSAL[1] == 4);   // ERR_CODE_BAD_STATE
}

// With the engine's source at hand (`pio run` fetches it; MYMESH_CPP=<path> points elsewhere): every CMD_* it
// defines must be in the tables above with the same code, and a handler that calls a send (or the CLI handler) must
// not be one this gate serves offline. Catches a MeshCore bump that adds a command or makes a local one transmit;
// the gate's list must then be checked again by hand.
static void testAgainstTheEngineSource() {
  const char* env = getenv("MYMESH_CPP");
  std::string path = env ? env : ".pio/libdeps/cardputer_adv_lora1262/MeshCore/examples/companion_radio/MyMesh.cpp";
  std::ifstream f(path);
  if (!f) {
    printf("  (engine source not found, cross-check skipped: %s)\n", path.c_str());
    return;
  }
  std::stringstream buf;
  buf << f.rdbuf();
  std::string src = buf.str();

  int defined = 0;
  std::regex def("#define (CMD_[A-Z0-9_]+)[ \t]+([0-9]+)");
  for (std::sregex_iterator m(src.begin(), src.end(), def), e; m != e; ++m) {
    std::string name = (*m)[1];
    int code = atoi((*m)[2].str().c_str());
    defined++;
    const Cmd* t = find(TRANSMITTING, COUNT(TRANSMITTING), 0, name.c_str());
    const Cmd* l = find(LOCAL, COUNT(LOCAL), 0, name.c_str());
    bool known = t || l || (name == "CMD_SEND_TELEMETRY_REQ" && code == TELEMETRY_REQ);
    if (!known) printf("  engine command not classified: %s %d\n", name.c_str(), code);
    CHECK(known);
    CHECK(!t || t->code == code);
    CHECK(!l || l->code == code);
  }
  CHECK(defined == COUNT(TRANSMITTING) + COUNT(LOCAL) + 1);

  // handleCmdFrame, one branch per `if (cmd_frame[0] == CMD_...` line
  size_t start = src.find("void MyMesh::handleCmdFrame(");
  size_t end = src.find("\n}\n", start);
  CHECK(start != std::string::npos && end != std::string::npos);
  if (start == std::string::npos || end == std::string::npos) return;
  std::regex branch("^ *(\\} else )?if \\(cmd_frame\\[0\\] == (CMD_[A-Z0-9_]+)");
  std::regex sends("\\b(send[A-Z][A-Za-z]*|shareContactZeroHop|advert)\\s*\\(");
  std::istringstream body(src.substr(start, end - start));
  std::string line, cur, block;
  int branches = 0;
  auto close = [&]() {
    if (cur.empty()) return;
    bool tx = std::regex_search(block, sends);
    bool local_tel = cur == "CMD_SEND_TELEMETRY_REQ" && block.find("len == 4") != std::string::npos;
    bool served = find(LOCAL, COUNT(LOCAL), 0, cur.c_str()) || local_tel;
    if (tx && served) printf("  engine handler transmits but is served offline: %s\n", cur.c_str());
    CHECK(!(tx && served));
    if (tx) CHECK(find(TRANSMITTING, COUNT(TRANSMITTING), 0, cur.c_str()) || cur == "CMD_SEND_TELEMETRY_REQ");
    branches++;
  };
  while (std::getline(body, line)) {
    std::smatch m;
    if (std::regex_search(line, m, branch)) {
      close();
      cur = m[2];
      block.clear();
    }
    block += line + "\n";
  }
  close();
  CHECK(branches >= defined);   // every command has at least one handler branch

  // the CLI (served offline) must not transmit either
  size_t cli = src.find("bool MyMesh::handleCommand(");
  size_t cli_end = src.find("\n}\n", cli);
  CHECK(cli != std::string::npos && cli_end != std::string::npos);
  if (cli != std::string::npos && cli_end != std::string::npos)
    CHECK(!std::regex_search(src.substr(cli, cli_end - cli), sends));
}

int main() {
  testTheEngineIsCovered();
  testWithRadioEverythingPasses();
  testTransmittingCommandsRefused();
  testLocalCommandsServed();
  testTelemetryOnlyForOurselves();
  testUnknownCommandsRefused();
  testEmptyFrameIsNotACommand();
  testRefusalIsAnErrorReply();
  testGateOnTheLink();
  testAgainstTheEngineSource();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
