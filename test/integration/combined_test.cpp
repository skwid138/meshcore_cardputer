// Integration tests for the combined review tree (Session 16, lane D1): fork #1 + #2 + #5 + #10 + #7 + #8 + #9.
// Not a fork contribution. ./test/integration/run.sh
//
// Each branch tests its own module on the host; none tests them together, and store.cpp's glue isn't host-covered.
// Here the real store.cpp (compiled into this file, so a power cycle can clear its RAM), msg_record.cpp,
// file_swap.cpp, lazy_save.cpp, sent_msgs.cpp and reboot_save.cpp run together on a fake SPIFFS (shim/SPIFFS.h),
// with main.cpp's link nesting as the merge resolved it. What ChatClient and MyMesh do on the loop task is
// transcribed where needed, with its source line at tree f740e74. All text is synthetic.
//
// A check marked RED documents a defect: it fails on the combined tree on purpose (red-first evidence).

#include "../../src/store.cpp"
#include "../../src/reboot_save.h"
#include "../../src/sent_msgs.h"

#include <vector>

uint32_t fake_millis;
FakeSerial Serial;
FakeEsp ESP;
FakeFs fakefs;
FakeSpiffs SPIFFS;

static int failures = 0, red_failures = 0;
static bool in_red = false;
#define CHECK(cond)                                                                    \
  do {                                                                                 \
    if (!(cond)) {                                                                     \
      printf("  %s %s:%d: %s\n", in_red ? "RED " : "FAIL", __FILE__, __LINE__, #cond); \
      if (in_red) red_failures++;                                                      \
      else failures++;                                                                 \
    }                                                                                  \
  } while (0)

// ---- records, the flash, a power cycle

static void convOf(uint8_t c[], uint8_t type, int k) {   // convOfContact / convOfChannel: type, then a key prefix
  c[0] = type;
  for (int b = 0; b < CONV_ID_LEN - 1; b++) c[1 + b] = (uint8_t)(0x10 * (k + 1) + b);
}

static Msg rec(uint8_t type, int k, uint8_t out, uint8_t status, uint32_t ts, const char* text) {
  Msg m;
  memset(&m, 0, sizeof(m));   // as msgAdd()
  convOf(m.conv, type, k);
  m.ts = m.sender_ts = ts;
  m.out = out;
  m.status = status;
  snprintf(m.text, sizeof(m.text), "%s", text);
  return m;
}

static void putLog(const std::vector<Msg>& v) {
  std::vector<uint8_t>& d = fakefs.files["/msgs"];
  d.resize(v.size() * sizeof(Msg));
  if (!v.empty()) memcpy(d.data(), v.data(), d.size());
}

static std::vector<Msg> flashLog(const char* path = "/msgs") {   // whole records only
  std::vector<Msg> v;
  if (!fakefs.has(path)) return v;
  const std::vector<uint8_t>& d = fakefs.files[path];
  v.resize(d.size() / sizeof(Msg));
  if (!v.empty()) memcpy(v.data(), d.data(), v.size() * sizeof(Msg));
  return v;
}

static bool sameBytes(const Msg& a, const Msg& b) { return memcmp(&a, &b, sizeof(Msg)) == 0; }

static SentState sent;   // ChatClient's table (RAM)

// RAM is lost and millis() restarts; setup() then loads the log (main.cpp: msgsLoad() after the mount).
static void powerCycle() {
  memset(msgs, 0, sizeof(msgs));
  msg_count = 0;
  msgs_save = LazySave();
  msg_seq = msg_added = 0;
  memset(&sent, 0, sizeof(sent));
  fake_millis = 0;
  fakefs.cut = false;
  fakefs.ops_left = -1;
  msgsLoad();
}

static void freshDevice() {
  fakefs = FakeFs();
  powerCycle();
}

// The parts of main.cpp's loop() (main.cpp:504-526) that touch the log: client.loop() frees expired ACK entries on
// every pass (chat_client.cpp:182), storeLoop() saves when due. 97 ms per pass here (a prime, so a pass doesn't
// land on an entry's expiry by chance and hide a broken lifetime check behind the sweep).
static void runFor(uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 97) {
    fake_millis += 97;
    ackExpire(sent, millis());
    storeLoop();
  }
}

// A stand-in for MeshCore's ACK hash, which covers (sender timestamp, attempt & 3, text) and our key, not the
// recipient (BaseChatMesh.cpp:451-471 at 81dbae5).
static uint32_t fakeAck(uint32_t ts, uint8_t attempt, const char* text) {
  uint32_t h = 0x811c9dc5u ^ ts;
  h = (h ^ (attempt & 3)) * 16777619u;
  for (const char* p = text; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  return h ? h : 1;
}

// ChatClient::sendDM + sendDMAttempt (chat_client.cpp:313-335), with the engine accepting it
static Msg* typedDM(int k, uint32_t ts, const char* text) {
  Msg* m = msgAdd();
  convOf(m->conv, CONV_DM, k);
  m->ts = m->sender_ts = ts;
  m->out = OUT_DEVICE;
  StrHelper::strncpy(m->text, text, sizeof(m->text));
  m->ack = fakeAck(ts, m->attempt, m->text);
  m->status = ST_SENDING;
  m->deadline = millis() + 12000;
  expectAck(sent, *m, millis(), 12000);   // #10 d92be14: the attempt's est_timeout (12 s, the floor D1 assumed)
  msgsChanged();
  return m;
}

// ChatClient::checkDMRetries' choice (chat_client.cpp:354-358): records it would send again or give up on now
static int retriesDue() {
  int n = 0;
  for (int i = 0; i < msgCount(); i++) {
    Msg* m = msgAt(i);
    if (m->status == ST_SENDING && (int32_t)(millis() - m->deadline) >= 0) n++;
  }
  return n;
}

static bool appRecordsNeverRetried() {   // checkDMRetries touches only ST_SENDING
  for (int i = 0; i < msgCount(); i++) if (msgAt(i)->out == OUT_APP && msgAt(i)->status == ST_SENDING) return false;
  return true;
}

// ---- the app's link, nested as main.cpp:26-34 resolves it: app_link(tap) -> reboot_save -> the phone's link

#define MAX_FRAME_SIZE 176
class BaseSerialInterface {   // MeshCore's src/helpers/BaseSerialInterface.h, its virtual calls (as test/host)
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

struct Phone : BaseSerialInterface {   // the app's end
  std::vector<std::vector<uint8_t>> in, out;
  size_t next = 0;
  bool drop = false;   // composition checks: the link takes nothing (writeFrame returns 0)
  int disables = 0;
  void enable() override { }
  void disable() override { disables++; }
  bool isEnabled() const override { return true; }
  bool isConnected() const override { return true; }
  bool isWriteBusy() const override { return false; }
  size_t writeFrame(const uint8_t src[], size_t len) override {
    if (drop) return 0;
    out.push_back(std::vector<uint8_t>(src, src + len));
    return len;
  }
  size_t checkRecvFrame(uint8_t dest[]) override {
    if (next == in.size()) return 0;
    std::vector<uint8_t>& f = in[next++];
    memcpy(dest, f.data(), f.size());
    return f.size();
  }
};

static Phone phone;
static void appSent(const AppSend& s);
static int reboot_flushes = 0;   // composition checks: how often the reboot link saved
static void rebootFlush() {
  reboot_flushes++;
  storeFlush();
}
static RebootSaveLink<BaseSerialInterface> reboot_save(phone, rebootFlush);   // main.cpp:31 (storeFlush)
static AppSendTap<BaseSerialInterface> app_link(reboot_save, appSent);       // main.cpp:34

// ChatClient::onAppSend (chat_client.cpp:339-352) for a DM: its conversation comes from the key
static int app_sent_calls = 0;   // composition checks: accepted app sends the tap reported
static void appSent(const AppSend& s) {
  uint8_t conv[CONV_ID_LEN] = {};
  app_sent_calls++;
  if (!s.dm) convOf(conv, CONV_CHANNEL, s.channel);   // composition checks: channel index k = conversation k
  logAppSend(sent, s, conv, "node", 1800000000, millis());
}

// MyMesh::checkSerialInterface + handleCmdFrame (MyMesh.cpp:2388-2391, 1132-1176, 1512-1516, 1968-1974 at 81dbae5),
// reduced to a DM send, the reboot and the factory reset. One frame is read and replied to before the next.
struct Engine {
  uint8_t cmd_frame[MAX_FRAME_SIZE + 1] = {};
  int reboots = 0, resets = 0, sends = 0;
  int unsaved_at_reboot = -1;
  bool reject_dm = false;   // composition checks: the engine refuses the DM (e.g. contact not found: an error frame)
  void loop() {
    size_t len = app_link.checkRecvFrame(cmd_frame);
    if (len == 0) return;
    if (cmd_frame[0] == 2 && len >= 14 && reject_dm) {
      uint8_t err[2] = { 1, 2 };   // writeErrFrame(ERR_CODE_NOT_FOUND)
      app_link.writeFrame(err, 2);
    } else if (cmd_frame[0] == 3 && len >= 7) {   // composition checks: a channel send, accepted (writeOKFrame)
      sends++;
      uint8_t ok[1] = { 0 };
      app_link.writeFrame(ok, 1);
    } else if (cmd_frame[0] == 2 && len >= 14) {
      uint8_t attempt = cmd_frame[2];
      uint32_t ts;
      memcpy(&ts, &cmd_frame[3], 4);
      char* text = (char*)&cmd_frame[13];
      text[len - 13] = 0;
      uint32_t ack = fakeAck(ts, attempt, text), timeout = 12000;
      uint8_t reply[10] = { 6, 1 };
      memcpy(&reply[2], &ack, 4);
      memcpy(&reply[6], &timeout, 4);
      sends++;
      app_link.writeFrame(reply, 10);
    } else if (cmd_frame[0] == 19 && memcmp(&cmd_frame[1], "reboot", 6) == 0) {
      reboots++;   // board.reboot()
      unsaved_at_reboot = msgsSaveState().unsaved ? 1 : 0;
    } else if (cmd_frame[0] == 51 && memcmp(&cmd_frame[1], "reset", 5) == 0) {
      app_link.disable();   // composition checks: _serial->disable() first (MyMesh.cpp:1966-1969)
      SPIFFS.format();   // _store->formatFileSystem(), then board.reboot()
      uint8_t ok[1] = { 0 };   // writeOKFrame() (MyMesh.cpp:1971): not a reply to a send, so never logged
      app_link.writeFrame(ok, 1);
      resets++;
      reboots++;
    } else {
      uint8_t err[2] = { 1, 1 };
      app_link.writeFrame(err, 2);
    }
  }
};
static Engine engine;

static void appDM(int k, uint8_t attempt, uint32_t ts, const char* text) {
  std::vector<uint8_t> f(13 + strlen(text));
  f[0] = 2;
  f[1] = 0;
  f[2] = attempt;
  memcpy(&f[3], &ts, 4);
  uint8_t conv[CONV_ID_LEN];
  convOf(conv, CONV_DM, k);
  memcpy(&f[7], &conv[1], 6);
  memcpy(&f[13], text, strlen(text));
  phone.in.push_back(f);
  engine.loop();
}

static void appFrame(const char* bytes, size_t len) {
  phone.in.push_back(std::vector<uint8_t>(bytes, bytes + len));
  engine.loop();
}
static void appReboot() { appFrame("\x13reboot", 7); }
static void appFactoryReset() { appFrame("\x33reset", 6); }

static Msg* findDM(int k, uint32_t ts, uint8_t out) {
  uint8_t conv[CONV_ID_LEN];
  convOf(conv, CONV_DM, k);
  for (int i = 0; i < msgCount(); i++) {
    Msg* m = msgAt(i);
    if (m->out == out && m->sender_ts == ts && memcmp(m->conv, conv, CONV_ID_LEN) == 0) return m;
  }
  return NULL;
}

// ===================================================================== #7 load x #5 OUT_APP x #9 lazy save

// Every kind of record any release or #5 writes loads byte for byte (but a retry in progress), is saved as loaded,
// and the second load and save change nothing: the normalisation is stable.
static void testRoundTripEveryKind() {
  freshDevice();
  std::vector<Msg> v;
  v.push_back(rec(CONV_DM, 0, 0, ST_RECV, 1800000000, "hello there"));
  v.back().unread = 1;
  v.push_back(rec(CONV_CHANNEL, 1, 0, ST_RECV, 1800000001, "someone: on channel"));
  v.push_back(rec(CONV_DM, 0, OUT_DEVICE, ST_SENT, 1800000002, "typed, sent"));
  v.push_back(rec(CONV_DM, 0, OUT_DEVICE, ST_ACKED, 1800000003, "typed, acked"));
  v.back().ack = 0x1234;
  v.push_back(rec(CONV_DM, 0, OUT_DEVICE, ST_FAILED, 1800000004, "typed, failed"));
  v.back().attempt = 2;
  v.push_back(rec(CONV_DM, 2, OUT_DEVICE, ST_SENDING, 1800000005, "typed, in flight"));
  v.back().deadline = 777;
  v.push_back(rec(CONV_CHANNEL, 1, OUT_DEVICE, ST_SENT, 1800000006, "node: typed on channel"));
  v.back().attempt = 3;   // repeats heard
  v.push_back(rec(CONV_DM, 3, OUT_APP, ST_SENT, 1800000007, "from the app"));
  v.back().attempt = 5;
  v.back().ack = 0x5678;
  v.push_back(rec(CONV_DM, 3, OUT_APP, ST_ACKED, 1800000008, "from the app, acked"));
  v.push_back(rec(CONV_CHANNEL, 1, OUT_APP, ST_SENT, 1800000009, "node: app on channel"));
  v.back().attempt = 2;
  putLog(v);
  powerCycle();
  CHECK(msgCount() == (int)v.size());
  for (int i = 0; i < msgCount() && i < (int)v.size(); i++) {
    Msg want = v[i];
    if (want.status == ST_SENDING) want.status = ST_FAILED;   // retries don't survive a reboot
    CHECK(sameBytes(*msgAt(i), want));
  }
  CHECK(!msgsSaveState().unsaved && fakefs.opens_w == 0);   // loading writes nothing
  CHECK(appRecordsNeverRetried() && retriesDue() == 0);
  std::vector<Msg> loaded(msgs, msgs + msgCount());
  msgsChanged();   // any change: the whole log is saved
  runFor(5100);
  CHECK(msgsSaveState().completed == 1 && !msgsSaveState().unsaved);
  std::vector<Msg> saved = flashLog();
  CHECK(saved.size() == loaded.size());
  for (size_t i = 0; i < saved.size() && i < loaded.size(); i++) CHECK(sameBytes(saved[i], loaded[i]));
  std::vector<uint8_t> first = fakefs.files["/msgs"];
  powerCycle();
  CHECK(msgCount() == (int)loaded.size());
  for (int i = 0; i < msgCount() && i < (int)loaded.size(); i++) CHECK(sameBytes(*msgAt(i), loaded[i]));
  msgsChanged();
  runFor(5100);
  CHECK(fakefs.files["/msgs"] == first);
  CHECK(!fakefs.has("/msgs.tmp"));
}

// Damaged records: a dropped one never comes back, a remapped one is saved as remapped (its direction byte kept),
// and the next load gives the same statuses as the first.
static void testDamagedRecordsSavedAsLoaded() {
  freshDevice();
  std::vector<Msg> v;
  v.push_back(rec(CONV_DM, 0, 0, ST_RECV, 1800000000, "valid one"));
  v.push_back(rec(7, 0, 0, ST_RECV, 1800000001, "unknown conversation type"));   // dropped
  v.push_back(rec(CONV_DM, 0, 0, ST_SENT, 1800000002, "received, but a send status"));   // -> ST_RECV
  v.push_back(rec(CONV_DM, 1, OUT_DEVICE, 9, 1800000003, "sent, unknown status"));      // -> ST_FAILED
  v.push_back(rec(CONV_DM, 1, OUT_APP, 200, 1800000004, "app, unknown status"));        // -> ST_FAILED, OUT_APP
  v.push_back(rec(CONV_DM, 1, OUT_APP, ST_SENDING, 1800000005, "app, sending"));       // -> ST_FAILED, OUT_APP
  v.push_back(rec(0, 0, OUT_APP, ST_SENT, 1800000006, "conversation type 0"));          // dropped
  Msg torn = rec(CONV_CHANNEL, 2, 0, ST_RECV, 1800000007, "");
  memset(torn.text, 'x', sizeof(torn.text));   // no terminator
  v.push_back(torn);
  putLog(v);
  powerCycle();
  CHECK(msgCount() == 6);
  CHECK(msgAt(0)->status == ST_RECV);
  CHECK(msgAt(1)->sender_ts == 1800000002 && msgAt(1)->status == ST_RECV && msgAt(1)->out == 0);
  CHECK(msgAt(2)->status == ST_FAILED && msgAt(2)->out == OUT_DEVICE);
  CHECK(msgAt(3)->status == ST_FAILED && msgAt(3)->out == OUT_APP);
  CHECK(msgAt(4)->status == ST_FAILED && msgAt(4)->out == OUT_APP);
  CHECK(msgAt(5)->text[MSG_TEXT_LEN] == 0 && strlen(msgAt(5)->text) == MSG_TEXT_LEN);
  CHECK(appRecordsNeverRetried() && retriesDue() == 0);
  // load alone writes nothing: the damaged file stays until the log next changes (a pin, not a requirement)
  CHECK(!msgsSaveState().unsaved && flashLog().size() == v.size());
  std::vector<Msg> loaded(msgs, msgs + msgCount());
  typedDM(4, 1800000100, "a new message");
  runFor(5100);
  std::vector<Msg> saved = flashLog();
  CHECK(saved.size() == 7);
  for (size_t i = 0; i < loaded.size() && i < saved.size(); i++) CHECK(sameBytes(saved[i], loaded[i]));
  powerCycle();
  CHECK(msgCount() == 7);
  for (int i = 0; i < 6 && i < msgCount(); i++) CHECK(sameBytes(*msgAt(i), loaded[i]));
  CHECK(msgAt(6)->status == ST_FAILED);   // the new typed DM was in flight: it shows failed after a reboot
}

// An app retry after a reboot (the same timestamp and text) merges into the loaded record, and its ACK marks it.
static void testAppRetryAfterRebootMerges() {
  freshDevice();
  fake_millis = 1000;
  appDM(0, 0, 1800000200, "did you get this?");
  CHECK(msgCount() == 1 && msgAt(0)->out == OUT_APP && msgAt(0)->status == ST_SENT);
  runFor(5100);
  CHECK(flashLog().size() == 1);
  powerCycle();
  CHECK(msgCount() == 1 && msgAt(0)->status == ST_SENT && msgAt(0)->out == OUT_APP);
  fake_millis = 2000;
  appDM(0, 1, 1800000200, "did you get this?");
  CHECK(msgCount() == 1 && msgAt(0)->attempt == 1);
  CHECK(ackRecv(sent, fakeAck(1800000200, 1, "did you get this?"), millis()));
  CHECK(msgAt(0)->status == ST_ACKED);
  // the first attempt's ACK can't be matched after the reboot (the table is RAM): the record is ACKed anyway here
  CHECK(!ackRecv(sent, fakeAck(1800000200, 0, "did you get this?"), millis()));
  runFor(5100);
  powerCycle();
  CHECK(msgCount() == 1 && msgAt(0)->status == ST_ACKED && msgAt(0)->out == OUT_APP && msgAt(0)->attempt == 1);
  CHECK(appRecordsNeverRetried());
}

// ===================================================================== #8 reboot save x #9 lazy save x swap recovery

// An app DM, then the app's reboot within the quiet time: the reboot frame saves first, through the nested links.
static void testRebootFrameSavesAppSendAtOnce() {
  freshDevice();
  engine = Engine();
  fake_millis = 1000;
  appDM(1, 0, 1800000300, "rebooting you now");
  CHECK(msgsSaveState().unsaved && flashLog().empty());
  fake_millis += 200;   // well inside the 5 s quiet time
  appReboot();
  CHECK(engine.reboots == 1 && engine.unsaved_at_reboot == 0);
  CHECK(msgsSaveState().completed == 1);
  std::vector<Msg> f = flashLog();
  CHECK(f.size() == 1 && f[0].out == OUT_APP && strcmp(f[0].text, "rebooting you now") == 0);
  CHECK(phone.out.size() >= 1 && phone.out.back().size() == 10);   // the DM's reply reached the app unchanged
  powerCycle();
  CHECK(msgCount() == 1 && msgAt(0)->status == ST_SENT);
}

// A failed save waits 30 s for its retry; the reboot frame tries at once, and that save completes.
static void testRebootFrameRetriesFailedSave() {
  freshDevice();
  engine = Engine();
  fake_millis = 1000;
  typedDM(0, 1800000400, "first");
  fakefs.write_keep = 10;   // the flush at close fails: the temp file is short
  runFor(5100);
  CHECK(msgsSaveState().failed == 1 && msgsSaveState().unsaved && flashLog().empty() && !fakefs.has("/msgs.tmp"));
  fakefs.write_keep = -1;
  fake_millis += 1000;   // the retry is still ~29 s away
  appReboot();
  CHECK(engine.reboots == 1 && engine.unsaved_at_reboot == 0 && msgsSaveState().completed == 1);
  CHECK(flashLog().size() == 1);
}

// The factory reset frame never saves: after the format, a pending app send must not write the log back.
static void testFactoryResetSavesNothing() {
  freshDevice();
  engine = Engine();
  fake_millis = 1000;
  appDM(1, 0, 1800000500, "pending when reset");
  CHECK(msgsSaveState().unsaved);
  appFactoryReset();
  CHECK(engine.resets == 1 && fakefs.files.empty() && msgsSaveState().attempts == 0);
}

// The only complete copy is the temp file and renames keep failing: the reboot save refuses (it doesn't write over
// it), and the engine reboots. RT.83 (S-1's fix) holds through #8's reboot path.
static void lastSaveStoppedBeforeRename() {
  freshDevice();
  fake_millis = 1000;
  for (int i = 0; i < 10; i++) typedDM(i % 3, 1800000600 + i, "history");
  runFor(5100);
  CHECK(flashLog().size() == 10);
  typedDM(0, 1800000700, "the newest");
  fakefs.rename_fails = true;   // the save removes /msgs, then its rename fails
  runFor(5100);
  CHECK(!fakefs.has("/msgs") && flashLog("/msgs.tmp").size() == 11 && msgsSaveState().failing);
}

static void testRebootSaveKeepsOnlyCopy() {
  lastSaveStoppedBeforeRename();
  engine = Engine();
  fake_millis += 1000;
  int opens = fakefs.opens_w;
  fakefs.write_keep = 5;   // and a write now would fail: writing over the temp file would lose the only copy
  appReboot();
  CHECK(engine.reboots == 1 && msgsSaveState().failed == 2);
  CHECK(fakefs.opens_w == opens);   // nothing written
  CHECK(flashLog("/msgs.tmp").size() == 11 && !fakefs.has("/msgs"));   // untouched
}

// RED (pre-existing in stock, narrowed by #9, not closed): after that reboot, the boot's recovery rename fails too, so
// msgsLoad() finds no /msgs and the log starts empty (the recorded "failed boot recovery loads an empty log"). The
// next completed save then replaces the history: once a rename works again (something freed space), swapSave()'s
// recover-first renames the 11-message temp file in and at once writes the near-empty RAM log over it.
static void testHistoryKeptAfterFailedBootRecovery() {
  lastSaveStoppedBeforeRename();
  engine = Engine();
  appReboot();
  powerCycle();   // the rename still fails at boot
  in_red = true;
  CHECK(msgCount() == 11);   // RED: 0
  in_red = false;
  fakefs.rename_fails = false;   // e.g. the engine's contacts save ran SPIFFS's GC
  fake_millis = 60000;
  typedDM(1, 1800000800, "after the reboot");
  runFor(5100);
  CHECK(msgsSaveState().completed == 1 && !fakefs.has("/msgs.tmp"));
  in_red = true;
  CHECK(flashLog().size() == 12);   // RED: 1, the 11 older messages are gone from the flash
  in_red = false;
}

// A power cut at every change the flash sees during a reboot-triggered save, then a boot: the log is the old one or
// the new one, whole, never less (store.cpp's glue + file_swap + msgsLoad + msgLoaded together).
static void testPowerCutDuringRebootSave() {
  for (int cut = 0; cut < 12; cut++) {
    freshDevice();
    engine = Engine();
    fake_millis = 1000;
    for (int i = 0; i < 5; i++) typedDM(i % 2, 1800000900 + i, "older");
    runFor(5100);
    CHECK(flashLog().size() == 5);
    appDM(2, 0, 1800000950, "just before the reboot");
    fakefs.ops_left = cut;
    appReboot();
    powerCycle();
    CHECK(msgCount() == 5 || msgCount() == 6);
    int older = 0;
    for (int i = 0; i < msgCount(); i++) older += strcmp(msgAt(i)->text, "older") == 0;
    CHECK(older == 5);
    if (msgCount() == 6) CHECK(msgAt(5)->out == OUT_APP && msgAt(5)->status == ST_SENT);
  }
}

// ===================================================================== #10 ACK expiry x #5 app status

// An ACK after its entry's lifetime marks nothing, an app record or a typed one, and changes no record.
static void testExpiredAckMarksNothing() {
  freshDevice();
  fake_millis = 1000;
  appDM(0, 0, 1800001000, "app, late ack");
  Msg* t = typedDM(1, 1800001001, "typed, late ack");
  uint32_t t_ack = t->ack;
  runFor(ACK_LIFETIME_MS + 100);   // the typed one is retried meanwhile in the device; not modelled here
  std::vector<Msg> before(msgs, msgs + msgCount());
  CHECK(!ackRecv(sent, fakeAck(1800001000, 0, "app, late ack"), millis()));
  CHECK(!ackRecv(sent, t_ack, millis()));
  for (int i = 0; i < msgCount(); i++) CHECK(sameBytes(*msgAt(i), before[i]));
  CHECK(findDM(0, 1800001000, OUT_APP)->status == ST_SENT);
  CHECK(appRecordsNeverRetried());
}

// The same text to two contacts in one second, from the app or typed: an ACK of that value marks neither and
// touches no record (a typed one keeps its attempt and deadline: only its own timeout retries it).
static void testAmbiguousAckTouchesNoRecord() {
  freshDevice();
  fake_millis = 1000;
  appDM(0, 0, 1800001100, "ok");
  appDM(1, 0, 1800001100, "ok");
  typedDM(2, 1800001100, "ok");
  std::vector<Msg> before(msgs, msgs + msgCount());
  CHECK(ackRecv(sent, fakeAck(1800001100, 0, "ok"), millis()));
  for (int i = 0; i < msgCount(); i++) CHECK(sameBytes(*msgAt(i), before[i]));
  CHECK(retriesDue() == 0 && appRecordsNeverRetried());
  CHECK(!ackRecv(sent, fakeAck(1800001100, 0, "ok"), millis()));   // a later copy: nothing either
}

// RED (introduced by #5's app sends, kept by #10): an ambiguous ACK drops its entries, and the code says "so no
// later copy of it can mark the wrong one" (sent_msgs.cpp:85-86). But the app's attempt 4 expects the same ACK as
// its attempt 0 (MeshCore hashes attempt & 3), so it makes the entry again, unflagged: a later copy of the other
// contact's ACK then marks this one delivered.
static void testAmbiguousAckNotRevivedByAppAttempt4() {
  freshDevice();
  fake_millis = 1000;
  appDM(0, 0, 1800001200, "same to both");   // to A
  appDM(1, 0, 1800001200, "same to both");   // to B, the same second
  uint32_t v0 = fakeAck(1800001200, 0, "same to both");
  CHECK(ackRecv(sent, v0, millis()));   // B's ACK: ambiguous, both entries dropped
  CHECK(findDM(0, 1800001200, OUT_APP)->status == ST_SENT && findDM(1, 1800001200, OUT_APP)->status == ST_SENT);
  for (uint8_t a = 1; a <= 4; a++) {   // the app retries A (it never heard A's ACK): attempts 1-3, then 4
    fake_millis += 15000;
    appDM(0, a, 1800001200, "same to both");
  }
  CHECK(fakeAck(1800001200, 4, "same to both") == v0);
  fake_millis += 1000;
  ackRecv(sent, v0, millis());   // a second copy of B's ACK (e.g. over another path)
  in_red = true;
  CHECK(findDM(0, 1800001200, OUT_APP)->status != ST_ACKED);   // RED: A is marked delivered by B's ACK
  in_red = false;
}

// ===================================================================== eviction at 96 x validation drops

// Dropped records free their room: 90 of 96 load, 6 new messages evict nothing loaded, the 7th evicts the busiest
// conversation's oldest; the saved log is 96 valid records and none of the dropped ones.
static void testDropsBeforeEviction() {
  freshDevice();
  std::vector<Msg> v;
  for (int i = 0; i < MSG_LOG_SIZE; i++) {
    if (i % 16 == 5) v.push_back(rec(9, 0, 0, ST_RECV, 1700000000 + i, "damaged"));
    else v.push_back(rec(i % 3 ? CONV_CHANNEL : CONV_DM, i % 3 ? 1 : 0, 0, ST_RECV, 1700000000 + i, "loaded"));
  }
  putLog(v);
  powerCycle();
  CHECK(msgCount() == 90);
  for (int i = 0; i < 6; i++) typedDM(4, 1800002000 + i, "new");
  CHECK(msgCount() == 96 && msgAt(0)->sender_ts == 1700000000);
  int channel_before = 0;
  for (int i = 0; i < msgCount(); i++) channel_before += msgAt(i)->conv[0] == CONV_CHANNEL;
  typedDM(4, 1800002010, "one more");
  CHECK(msgCount() == 96);
  int channel_after = 0;
  for (int i = 0; i < msgCount(); i++) channel_after += msgAt(i)->conv[0] == CONV_CHANNEL;
  CHECK(channel_after == channel_before - 1 && msgAt(0)->sender_ts == 1700000000);   // the busiest lost its oldest
  runFor(5100);
  std::vector<Msg> f = flashLog();
  CHECK(f.size() == 96);
  int damaged = 0;
  for (size_t i = 0; i < f.size(); i++) damaged += strcmp(f[i].text, "damaged") == 0;
  CHECK(damaged == 0);
}

// A file longer than the log (only damaged or foreign software writes one): the load reads past the drops up to 96
// records, and a save keeps those 96.
static void testLongFileLoadsUpTo96() {
  freshDevice();
  std::vector<Msg> v;
  for (int i = 0; i < 100; i++) v.push_back(rec(i < 4 ? 0 : CONV_DM, 0, 0, ST_RECV, 1700000000 + i, "m"));
  putLog(v);
  powerCycle();
  // RED (composition difference, #7 x #9 resolution): #9 reads at most 96 records once (swapLoad, cap = sizeof(msgs))
  // and #7's check then drops the damaged ones, so the 4 dropped records are not back-filled from records 96-99, as
  // #7's own read loop did. Records 96-99 (the newest) are then not kept by the next save, as in the deployed build
  // and #9 alone (file_swap.h: "path itself bigger than cap is read up to cap, as before").
  in_red = true;
  CHECK(msgCount() == 96 && msgAt(0)->sender_ts == 1700000004 && msgAt(95)->sender_ts == 1700000099);
  in_red = false;
  CHECK(msgCount() == 92 && msgAt(0)->sender_ts == 1700000004 && msgAt(91)->sender_ts == 1700000095);   // composed
  msgsChanged();
  runFor(5100);
  in_red = true;
  CHECK(flashLog().size() == 96);
  in_red = false;
  CHECK(flashLog().size() == 92);   // composed: the valid records among the first 96
}

// A record evicted while its ACK is still expected: the ACK marks nothing else, and a later app retry of an evicted
// app message is a new record (documented in #5).
static void testEvictedRecordsAck() {
  freshDevice();
  fake_millis = 1000;
  Msg* t = typedDM(0, 1800003000, "evicted soon");
  uint32_t ack = t->ack;
  for (int i = 0; i < MSG_LOG_SIZE; i++) {   // the busiest conversation is 0's own: its oldest goes first
    Msg* m = msgAdd();
    convOf(m->conv, CONV_DM, 0);
    m->ts = m->sender_ts = 1800003001 + i;
    snprintf(m->text, sizeof(m->text), "filler %d", i);
  }
  CHECK(findDM(0, 1800003000, OUT_DEVICE) == NULL);
  std::vector<Msg> before(msgs, msgs + msgCount());
  CHECK(ackRecv(sent, ack, millis()));   // still expected, but no record is left to mark
  for (int i = 0; i < msgCount(); i++) CHECK(sameBytes(*msgAt(i), before[i]));
}

// ===================================================================== composition checks (h13, tree 0907cb9f)
//
// Heads: #1 7f27c7d, #2 010cfcb, #5 948bf01, #10 d92be14, #7 944ae44, #8 a43f94e, #9 0fd767e, #11 b7a6de2.
// Glue that is Arduino code is transcribed below with its line in tree 0907cb9f; the modules are the real ones.

#define DM_MAX_ATTEMPTS 3   // chat_client.h:12

struct Radio { int dm_tx = 0; };   // DM attempts the engine was given
static Radio radio;

// ChatClient::sendDMAttempt (chat_client.cpp:322-336), the engine accepting every attempt with est_timeout 12 s;
// the engine sets m.ack (MeshCore hashes sender timestamp, attempt & 3 and text: fakeAck)
static void sendDMAttempt(Msg& m) {
  uint32_t est_timeout = 12000;
  m.ack = fakeAck(m.sender_ts, m.attempt, m.text);
  radio.dm_tx++;
  m.status = ST_SENDING;
  m.deadline = millis() + est_timeout;
  expectAck(sent, m, millis(), est_timeout);
  msgsChanged();
}

// ChatClient::checkDMRetries (chat_client.cpp:354-376), the contact always found
static void checkDMRetries() {
  uint32_t t = millis();
  for (int i = 0; i < msgCount(); i++) {
    Msg* m = msgAt(i);
    if (m->status != ST_SENDING || (int32_t)(t - m->deadline) < 0) continue;
    if (m->attempt + 1 >= DM_MAX_ATTEMPTS) {
      m->status = ST_FAILED;
      msgsChanged();
      msg_seq++;
      continue;
    }
    m->attempt++;
    sendDMAttempt(*m);
  }
}

// ChatClient::sendDM (chat_client.cpp:314-320)
static Msg* sendDM(int k, uint32_t ts, const char* text) {
  Msg* m = msgAdd();
  convOf(m->conv, CONV_DM, k);
  m->ts = m->sender_ts = ts;
  m->out = OUT_DEVICE;
  StrHelper::strncpy(m->text, text, sizeof(m->text));
  sendDMAttempt(*m);
  return m;
}

// main.cpp loop() (main.cpp:526-549): client.loop() = checkDMRetries + ackExpire (chat_client.cpp:180-182), storeLoop.
// Returns the millis() of every save attempt made meanwhile.
static std::vector<uint32_t> deviceRun(uint32_t ms) {
  std::vector<uint32_t> at;
  for (uint32_t t = 0; t < ms; t += 97) {
    fake_millis += 97;
    checkDMRetries();
    ackExpire(sent, millis());
    uint32_t before = msgsSaveState().attempts;
    storeLoop();
    if (msgsSaveState().attempts != before) at.push_back(millis());
  }
  return at;
}

// #8 + #11 glue (composed tree 9ab4dff): CardputerBoard::handleCommand (main.cpp:152-155), powerOffSave
// (main.cpp:260-272), powerOff (main.cpp:274-275), powerOffScreen (ui.cpp:311-327: the save at 321-324),
// CardputerBoard::powerOff (main.cpp:251);
// MyMesh::handleCommand's order (MyMesh.cpp:2095-2107 @81dbae5): the board's hook first, then "reboot", "poweroff".
static bool off_save_done = false, off_saved = false;
static int screen_not_saved = 0, deep_sleeps = 0, cli_reboots = 0;
static bool powerOffSave() {
  if (off_save_done) return off_saved;
  off_save_done = true;
  storeFlush();   // wdStop() first: the logger isn't modelled
  off_saved = !msgsSaveState().unsaved;
  const char* held = storeNotSaving();     // the settings and quick replies too: their last save failed, or held
  Serial.printf("power off: %s%s%s\n", off_saved ? "no unsaved msgs" : "msgs NOT saved", held[0] ? "; not saving: " : "",
                held);
  return off_saved;
}
static void powerOffNow() {   // main.cpp powerOff(): the save (once), then deep sleep
  powerOffSave();
  deep_sleeps++;
}
static void powerOffScreen() {
  if (!powerOffSave()) screen_not_saved++;   // "Messages not saved"
  powerOffNow();
}
static bool boardHandleCommand(const char* command) {
  if (rebootCommand(command)) storeFlush();
  return false;
}
static void cliCommand(const char* command) {   // MyMesh::handleCommand, the parts that matter here
  if (boardHandleCommand(command)) return;
  if (strcmp(command, "reboot") == 0) cli_reboots++;   // board.reboot()
  else if (strcmp(command, "poweroff") == 0 || strcmp(command, "shutdown") == 0) powerOffScreen();   // board.powerOff()
}
static void resetPowerOff() {
  off_save_done = off_saved = false;
  screen_not_saved = deep_sleeps = cli_reboots = 0;
}

static void freshAll() {
  freshDevice();
  engine = Engine();
  phone = Phone();
  radio = Radio();
  app_sent_calls = reboot_flushes = 0;
  resetPowerOff();
}

static void appChannel(int k, uint32_t ts, const char* text) {   // CMD_SEND_CHANNEL_TXT_MSG, plain, channel k
  std::vector<uint8_t> f(7 + strlen(text));
  f[0] = 3;
  f[1] = 0;
  f[2] = (uint8_t)k;
  memcpy(&f[3], &ts, 4);
  memcpy(&f[7], text, strlen(text));
  phone.in.push_back(f);
  engine.loop();
}

// ---- one accepted app attempt, logged exactly once, through the nested links (tap -> reboot save -> phone)

static void testAppAttemptLoggedOnceThroughNesting() {
  freshAll();
  fake_millis = 1000;
  appDM(0, 0, 1800004000, "one attempt");
  CHECK(engine.sends == 1 && app_sent_calls == 1 && msgCount() == 1);
  CHECK(phone.out.size() == 1 && phone.out[0].size() == 10 && phone.out[0][0] == 6);   // the reply, unchanged
  uint32_t engine_ack;
  memcpy(&engine_ack, &phone.out[0][2], 4);
  CHECK(msgAt(0)->out == OUT_APP && msgAt(0)->status == ST_SENT && msgAt(0)->ack == engine_ack);
  CHECK(reboot_flushes == 0);   // a send is no reboot
  // a frame that isn't a send, then its error reply: nothing more logged (the reply pairs with its own command)
  appFrame("\x7f", 1);
  CHECK(app_sent_calls == 1 && msgCount() == 1 && phone.out.size() == 2 && phone.out[1][0] == 1);
  // the app's next attempt of the same message: one more accepted attempt, logged once, the same record
  appDM(0, 1, 1800004000, "one attempt");
  CHECK(engine.sends == 2 && app_sent_calls == 2 && msgCount() == 1 && msgAt(0)->attempt == 1);
  // its ACK marks it; the first attempt's ACK still counts (kept for its lifetime)
  CHECK(ackRecv(sent, fakeAck(1800004000, 1, "one attempt"), millis()) && msgAt(0)->status == ST_ACKED);
  // a channel send through the same links: one accepted command, one record
  appChannel(2, 1800004001, "on the channel");
  CHECK(app_sent_calls == 3 && msgCount() == 2 && msgAt(1)->conv[0] == CONV_CHANNEL && msgAt(1)->status == ST_SENT);
  CHECK(strcmp(msgAt(1)->text, "node: on the channel") == 0);
  CHECK(appRecordsNeverRetried());
}

static void testRefusedAppSendNotLogged() {
  freshAll();
  fake_millis = 1000;
  engine.reject_dm = true;
  appDM(0, 0, 1800004100, "refused");
  CHECK(app_sent_calls == 0 && msgCount() == 0 && !msgsSaveState().unsaved);
  CHECK(phone.out.size() == 1 && phone.out[0][0] == 1);
  engine.reject_dm = false;
  // the link takes nothing (Bluetooth gone): the engine queued it anyway, so it is logged, once
  phone.drop = true;
  appDM(0, 0, 1800004101, "queued, reply lost");
  CHECK(engine.sends == 1 && app_sent_calls == 1 && msgCount() == 1 && phone.out.size() == 1);
}

// The reboot link sees the engine's buffer: a reboot frame saves exactly once, before the engine reboots, and the tap
// logs nothing for it; a short frame that leaves "reboot" behind reboots the engine and saves too (they agree).
static void testRebootFrameSavesOnceTapLogsNothing() {
  freshAll();
  fake_millis = 1000;
  appDM(1, 0, 1800004200, "then reboot");
  uint32_t attempts = msgsSaveState().attempts;
  appReboot();
  CHECK(engine.reboots == 1 && reboot_flushes == 1 && msgsSaveState().attempts == attempts + 1);
  CHECK(engine.unsaved_at_reboot == 0 && app_sent_calls == 1 && flashLog().size() == 1);
  appFrame("\x13", 1);   // the rest of the buffer still reads "reboot" (reboot_save.h:18-20)
  CHECK(engine.reboots == 2 && reboot_flushes == 2);
  CHECK(msgsSaveState().attempts == attempts + 1);   // nothing unsaved: storeFlush writes nothing
  // the factory reset passes through both links (disable reaches the phone) and saves nothing
  appDM(1, 0, 1800004201, "pending at reset");
  uint32_t a2 = msgsSaveState().attempts;
  appFactoryReset();
  CHECK(engine.resets == 1 && phone.disables == 1 && reboot_flushes == 2 && msgsSaveState().attempts == a2);
  CHECK(fakefs.files.empty() && app_sent_calls == 2);   // its OK frame was not taken for a send's reply
}

// ---- no unintended retry

static Msg withDeadline(Msg m, uint32_t d) {
  m.deadline = d;
  return m;
}

// Records loaded from flash (from /msgs, from the only-copy temp file, from a cut temp file) are never sent again:
// a typed one saved while it was being retried loads as failed, whichever file it came from (#7's check runs on every
// record #9's single read returns).
static void testLoadedRecordsNeverResent() {
  for (int where = 0; where < 3; where++) {
    freshAll();
    std::vector<Msg> v;
    v.push_back(withDeadline(rec(CONV_DM, 0, OUT_DEVICE, ST_SENDING, 1800005000, "was retrying"), 1));
    v.push_back(withDeadline(rec(CONV_DM, 1, OUT_APP, ST_SENDING, 1800005001, "app, sending (damaged)"), 1));
    v.push_back(rec(CONV_DM, 2, OUT_APP, ST_SENT, 1800005002, "app, sent"));
    v.push_back(withDeadline(rec(CONV_DM, 3, 3, ST_SENDING, 1800005003, "unknown direction"), 1));
    v.push_back(rec(CONV_DM, 0, 0, ST_RECV, 1800005004, "received"));
    putLog(v);
    if (where >= 1) {   // the only copy is the temp file (its rename failed)
      fakefs.files["/msgs.tmp"] = fakefs.files["/msgs"];
      fakefs.files.erase("/msgs");
      fakefs.rename_fails = true;
    }
    if (where == 2) fakefs.files["/msgs.tmp"].resize(5 * sizeof(Msg) - 7);   // cut: not a whole save, 4 whole records
    powerCycle();
    CHECK(msgCount() == (where == 2 ? 4 : 5));
    for (int i = 0; i < msgCount(); i++) CHECK(msgAt(i)->status != ST_SENDING);
    CHECK(msgAt(0)->status == ST_FAILED && msgAt(1)->status == ST_FAILED && msgAt(3)->status == ST_FAILED);
    std::vector<Msg> loaded(msgs, msgs + msgCount());
    deviceRun(600000);   // 10 minutes of the loop
    CHECK(radio.dm_tx == 0 && retriesDue() == 0 && appRecordsNeverRetried());
    for (int i = 0; i < msgCount(); i++) CHECK(sameBytes(*msgAt(i), loaded[i]));
    fakefs.clearFaults();
  }
}

// A typed DM is retried until an ACK attributed to it: an ambiguous one (an app DM to another contact with the same
// text in the same second) or an unrelated one doesn't stop it; its own does, and nothing is sent after that.
static void testTypedRetriesStopOnlyOnOwnAck() {
  freshAll();
  fake_millis = 1000;
  Msg* t = sendDM(0, 1800006000, "OK");
  appDM(1, 0, 1800006000, "OK");   // the same ACK value: ambiguous
  CHECK(radio.dm_tx == 1 && t->status == ST_SENDING);
  uint32_t v0 = fakeAck(1800006000, 0, "OK");
  CHECK(ackRecv(sent, v0, millis()));   // ambiguous: marks neither
  CHECK(!ackRecv(sent, fakeAck(1800006000, 0, "other"), millis()));
  CHECK(msgAt(0)->status == ST_SENDING && msgAt(1)->status == ST_SENT);
  deviceRun(12100);   // its timeout: attempt 1
  CHECK(radio.dm_tx == 2 && msgAt(0)->attempt == 1 && msgAt(0)->status == ST_SENDING);
  CHECK(!ackRecv(sent, v0, millis()) && msgAt(0)->status == ST_SENDING);   // a late copy of the ambiguous one
  CHECK(ackRecv(sent, fakeAck(1800006000, 1, "OK"), millis()));
  CHECK(msgAt(0)->status == ST_ACKED && msgAt(1)->status == ST_SENT);   // only the typed one: it registered v1
  deviceRun(120000);
  CHECK(radio.dm_tx == 2);   // no retry after its ACK
  // without an ACK: exactly DM_MAX_ATTEMPTS transmissions, then failed, then nothing
  sendDM(2, 1800006100, "nobody hears this");
  deviceRun(600000);
  CHECK(radio.dm_tx == 2 + DM_MAX_ATTEMPTS && msgAt(msgCount() - 1)->status == ST_FAILED);
}

// #9 refusing saves (a hold, or the only copy in the temp file) never makes a save storm: one attempt per 30 s at
// most, however many changes come, and none of them writes anything.
static void checkRetryCeiling(const std::vector<uint32_t>& at, uint32_t ms) {
  CHECK(!at.empty() && at.size() <= ms / LAZY_RETRY_MS + 1);
  for (size_t i = 1; i < at.size(); i++) CHECK(at[i] - at[i - 1] >= LAZY_RETRY_MS && at[i] - at[i - 1] <= LAZY_RETRY_MS + 97);
}

static void testRefusedSavesKeepTheCeiling() {
  // (a) the boot couldn't size /msgs (HOLD_UNKNOWN): nothing read, nothing may be written this session
  freshAll();
  std::vector<Msg> v;
  for (int i = 0; i < 5; i++) v.push_back(rec(CONV_DM, 0, 0, ST_RECV, 1800007000 + i, "kept"));
  putLog(v);
  std::vector<uint8_t> file = fakefs.files["/msgs"];
  fakefs.stat_fail_path = "/msgs";
  fakefs.stat_fails = 1;
  powerCycle();
  CHECK(msgCount() == 0 && strcmp(msgsFileFlags(), " held") == 0);
  int opens = fakefs.opens_w;
  std::vector<uint32_t> at;
  for (int s = 0; s < 600; s++) {   // a change every second for 10 minutes
    msgsChanged();
    std::vector<uint32_t> a = deviceRun(1000);
    at.insert(at.end(), a.begin(), a.end());
  }
  checkRetryCeiling(at, 600000);
  CHECK(msgsSaveState().failed == msgsSaveState().attempts && msgsSaveState().unsaved);
  CHECK(fakefs.opens_w == opens && fakefs.files["/msgs"] == file && !fakefs.has("/msgs.tmp"));
  CHECK(strstr(Serial.last, "msgs save failed") != NULL);
  CHECK(strstr(Serial.last, "attempts), next try in 30 s") != NULL);   // a lazy save: a retry follows
  CHECK(strcmp(storeNotSaving(), "msgs") == 0);
  fakefs.clearFaults();
  powerCycle();   // the next boot reads it again
  CHECK(msgCount() == 5);

  // (b) the only copy is the temp file and renames keep failing
  lastSaveStoppedBeforeRename();
  int opens2 = fakefs.opens_w;
  std::vector<uint8_t> tmp = fakefs.files["/msgs.tmp"];
  std::vector<uint32_t> at2;
  for (int s = 0; s < 300; s++) {
    typedDM(s % 3, 1800007100 + s, "more");
    std::vector<uint32_t> a = deviceRun(1000);
    at2.insert(at2.end(), a.begin(), a.end());
  }
  checkRetryCeiling(at2, 300000);
  CHECK(fakefs.opens_w == opens2 && fakefs.files["/msgs.tmp"] == tmp && !fakefs.has("/msgs"));
  fakefs.clearFaults();
}

// ---- reboot and power off

// The app's reboot while #9 holds the file: #8's save runs, is refused without writing, and says so on serial; the
// engine reboots with the change unsaved; the next boot reads the held file again (the session's message is lost,
// as reported).
static void testRebootSaveRefusedByHoldIsReported() {
  freshAll();
  std::vector<Msg> v;
  for (int i = 0; i < 6; i++) v.push_back(rec(CONV_DM, 1, 0, ST_RECV, 1800008000 + i, "older"));
  putLog(v);
  std::vector<uint8_t> file = fakefs.files["/msgs"];
  fakefs.read_keep = 3 * sizeof(Msg) + 10;   // the read stops early (EIO): HOLD_READ
  powerCycle();
  // #9 651d296 reads 251 bytes a call (one SPIFFS page's data) and a failed call returns nothing: what came before
  // the failing page is kept
  long kept = (fakefs.read_keep / 251 * 251) / (long)sizeof(Msg);
  CHECK(kept >= 1 && msgCount() == kept && strcmp(msgsFileFlags(), " held") == 0);
  CHECK(strcmp(storeNotSaving(), "msgs") == 0);   // #9 6755551: the status bar's "!" and the boot toast
  fakefs.read_keep = -1;
  fake_millis = 1000;
  appDM(2, 0, 1800008100, "sent during the hold");
  int opens = fakefs.opens_w;
  appReboot();
  CHECK(engine.reboots == 1 && reboot_flushes == 1 && engine.unsaved_at_reboot == 1);
  CHECK(msgsSaveState().attempts == 1 && msgsSaveState().failed == 1);
  // C-N2: the reboot path's save is the last one (storeFlush: no retry follows), so no "next try in 30 s"
  CHECK(strcmp(Serial.last, "msgs save failed (1 of 1 attempts)") == 0);
  CHECK(fakefs.opens_w == opens && fakefs.files["/msgs"] == file);
  powerCycle();
  CHECK(msgCount() == 6 && strcmp(msgsFileFlags(), "") == 0);
}

// The reboot save fails (the write is cut short at close): it says so, and the previous file is untouched.
static void testRebootSaveFailureIsReported() {
  freshAll();
  fake_millis = 1000;
  for (int i = 0; i < 4; i++) typedDM(0, 1800008200 + i, "saved");
  runFor(5100);
  std::vector<uint8_t> file = fakefs.files["/msgs"];
  appDM(1, 0, 1800008300, "not saved");
  fakefs.write_keep = 10;
  appReboot();
  CHECK(engine.reboots == 1 && engine.unsaved_at_reboot == 1);
  CHECK(strcmp(Serial.last, "msgs save failed (1 of 2 attempts)") == 0);   // C-N2: no retry promised
  CHECK(strcmp(storeNotSaving(), "msgs") == 0 && reboot_flushes == 1 && msgsSaveState().attempts == 2);
  CHECK(fakefs.files["/msgs"] == file && !fakefs.has("/msgs.tmp"));
  fakefs.clearFaults();
}

// MeshCore's CLI: "reboot" saves through the board's hook; "poweroff" doesn't (the hook passes it on), and the
// device's power off then saves once: one save attempt in all, though powerOffScreen and powerOff both ask.
static void testCliRebootAndPowerOffSaveOnce() {
  freshAll();
  fake_millis = 1000;
  typedDM(0, 1800009000, "before cli reboot");
  cliCommand("reboot");
  CHECK(cli_reboots == 1 && msgsSaveState().attempts == 1 && !msgsSaveState().unsaved && flashLog().size() == 1);
  typedDM(0, 1800009001, "before cli poweroff");
  cliCommand("poweroff");
  CHECK(msgsSaveState().attempts == 2 && deep_sleeps == 1 && screen_not_saved == 0 && off_saved);
  CHECK(strcmp(Serial.last, "power off: no unsaved msgs") == 0 && flashLog().size() == 2);
  resetPowerOff();
  cliCommand("shutdown");   // nothing unsaved: no attempt, and it says so
  CHECK(msgsSaveState().attempts == 2 && deep_sleeps == 1 && off_saved && screen_not_saved == 0);
  // a save that fails: the CLI power off still makes one attempt only (the hook passes "poweroff" on unsaved)
  resetPowerOff();
  typedDM(0, 1800009002, "unsaved at cli poweroff");
  fakefs.write_keep = 10;
  cliCommand("poweroff");
  CHECK(msgsSaveState().attempts == 3 && msgsSaveState().failed == 1 && deep_sleeps == 1 && !off_saved);
  CHECK(screen_not_saved == 1 && strcmp(Serial.last, "power off: msgs NOT saved; not saving: msgs") == 0);
  fakefs.clearFaults();
}

// The power off is truthful: a refused (hold) or failed save shows "Messages not saved" and says NOT saved; one
// attempt only, and the power off goes on.
static void testPowerOffTruthful() {
  for (int mode = 0; mode < 3; mode++) {
    freshAll();
    std::vector<Msg> v;
    for (int i = 0; i < 3; i++) v.push_back(rec(CONV_DM, 1, 0, ST_RECV, 1800009100 + i, "older"));
    putLog(v);
    if (mode == 1) {
      fakefs.stat_fail_path = "/msgs";
      fakefs.stat_fails = 1;   // HOLD_UNKNOWN
    }
    powerCycle();
    fake_millis = 1000;
    typedDM(0, 1800009200, "unsaved at power off");
    if (mode == 2) fakefs.write_keep = 10;
    powerOffScreen();
    powerOffNow();   // powerOff() asks again: no second attempt
    bool ok = mode == 0;
    CHECK(deep_sleeps == 2 && msgsSaveState().attempts == 1 && off_saved == ok && screen_not_saved == (ok ? 0 : 1));
    CHECK(strcmp(Serial.last, ok ? "power off: no unsaved msgs" : "power off: msgs NOT saved; not saving: msgs") == 0);
    if (!ok) CHECK(strcmp(Serial.prev, "msgs save failed (1 of 1 attempts)") == 0);   // the last save: no retry
    CHECK(flashLog().size() == (ok ? 4u : 3u));
    fakefs.clearFaults();
  }
}

// ---- #9 651d296 x #7: data read as missing, and resave, through the resolved msgsLoad()

// 7 records: 5 whole ones before the gap (1,004 bytes in four 251-byte reads; a damaged one, dropped by #7, and one
// saved ST_SENDING, failed by #7), 2 after it.
static std::vector<Msg> logWithGap(uint32_t ts) {
  std::vector<Msg> v;
  v.push_back(rec(CONV_DM, 1, 0, ST_RECV, ts, "kept 0"));
  v.push_back(rec(CONV_DM, 1, OUT_DEVICE, ST_SENDING, ts + 1, "kept 1, sending"));   // -> ST_FAILED
  v.push_back(rec(9, 0, 0, ST_RECV, ts + 2, "damaged"));                            // #7: dropped
  v.push_back(rec(CONV_DM, 1, 0, ST_RECV, ts + 3, "kept 3"));
  v.push_back(rec(CONV_DM, 1, 0, ST_RECV, ts + 4, "kept 4"));
  v.push_back(rec(CONV_DM, 1, 0, ST_RECV, ts + 5, "after the gap 5"));
  v.push_back(rec(CONV_DM, 1, 0, ST_RECV, ts + 6, "after the gap 6"));
  return v;
}
static const long GAP = 1024;   // past four 251-byte reads (1,004 bytes): 5 whole records of 188

// /msgs reads as missing part-way and no whole, non-empty temp file is beside it (none; empty; 4096 bytes, a save cut
// at the stdio buffer; or one that can't be sized): the boot keeps /msgs and holds. Nothing on flash changes, no save
// is armed (a held file must not arm one), a later change's save is refused without writing, and #7's check runs on
// what was read. Once /msgs reads whole, the next boot loads it all; a temp file still beside it then asks for one save
// at once (resave), which drops it.
static void testGoneLogHeldNothingWritten() {
  for (int tmp = 0; tmp < 4; tmp++) {
    freshAll();
    putLog(logWithGap(1800010000));
    if (tmp == 1) fakefs.files["/msgs.tmp"].clear();
    if (tmp == 2) fakefs.files["/msgs.tmp"].assign(4096, 0x5a);
    if (tmp == 3) {
      fakefs.files["/msgs.tmp"].assign(4096, 0x5a);
      fakefs.stat_fail_path = "/msgs.tmp";
      fakefs.stat_fails = 1;   // its size can't be told: HOLD_UNKNOWN
    }
    fakefs.gone_path = "/msgs";
    fakefs.gone_after = GAP;
    std::map<std::string, std::vector<uint8_t>> before = fakefs.files;
    int opens = fakefs.opens_w, removes = fakefs.removes, renames = fakefs.renames;
    powerCycle();
    CHECK((GAP / 251 * 251) / (long)sizeof(Msg) == 5);
    CHECK(msgCount() == 4 && strcmp(msgAt(0)->text, "kept 0") == 0 && msgAt(1)->status == ST_FAILED);
    CHECK(strcmp(msgAt(2)->text, "kept 3") == 0 && strcmp(msgAt(3)->text, "kept 4") == 0);
    CHECK(strcmp(msgsFileFlags(), " gone held") == 0 && strcmp(storeNotSaving(), "msgs") == 0);
    CHECK(strstr(Serial.prev, "/msgs: data read as missing after 940 of 1316 bytes") != NULL);
    CHECK(strstr(Serial.prev, "kept, nothing saved before the next boot") != NULL);
    CHECK((tmp == 3) == (strstr(Serial.prev, "its temp file can't be sized") != NULL));
    CHECK(strcmp(Serial.last, "msgs: 1 damaged records dropped") == 0);
    CHECK(!msgsSaveState().unsaved);   // no save armed
    runFor(60000);
    CHECK(msgsSaveState().attempts == 0);
    CHECK(fakefs.files == before && fakefs.opens_w == opens && fakefs.removes == removes && fakefs.renames == renames);
    typedDM(0, 1800010100, "new while held");
    runFor(5200);
    CHECK(msgsSaveState().attempts == 1 && msgsSaveState().failed == 1 && msgsSaveState().unsaved);
    CHECK(fakefs.files == before && fakefs.opens_w == opens);   // refused without writing
    fakefs.clearFaults();   // e.g. a later collection relinked the moved page: /msgs reads whole
    powerCycle();
    CHECK(msgCount() == 6 && strcmp(msgAt(5)->text, "after the gap 6") == 0 && msgAt(1)->status == ST_FAILED);
    bool beside = tmp != 0;
    CHECK(msgsSaveState().unsaved == beside && strcmp(storeNotSaving(), "") == 0);
    runFor(60000);
    CHECK(msgsSaveState().attempts == (beside ? 1u : 0u) && msgsSaveState().failed == 0 && !msgsSaveState().unsaved);
    CHECK(!fakefs.has("/msgs.tmp") == beside || tmp == 0);
    if (beside) {
      std::vector<Msg> f = flashLog();
      CHECK(f.size() == 6 && !fakefs.has("/msgs.tmp"));
      for (size_t i = 0; i < f.size() && i < 6; i++) CHECK(sameBytes(f[i], *msgAt((int)i)));
    }
  }
}

// /msgs reads as missing and a whole, non-empty temp file is beside it (a save written after it): the boot reads the
// temp file in place, removes /msgs and renames it in, #7 checks what it read, and exactly one save follows within 5 s.
static void testGoneLogTakesWholeTempAndSavesOnce() {
  freshAll();
  putLog(logWithGap(1800010200));
  std::vector<Msg> later;
  later.push_back(rec(CONV_DM, 2, 0, ST_RECV, 1800010300, "later 0"));
  later.push_back(rec(9, 0, 0, ST_RECV, 1800010301, "damaged"));
  later.push_back(rec(CONV_DM, 2, OUT_DEVICE, ST_SENDING, 1800010302, "later 2, sending"));
  later.push_back(rec(CONV_DM, 2, 0, ST_RECV, 1800010303, "later 3"));
  std::vector<uint8_t>& tf = fakefs.files["/msgs.tmp"];
  tf.resize(later.size() * sizeof(Msg));
  memcpy(tf.data(), later.data(), tf.size());
  fakefs.gone_path = "/msgs";
  fakefs.gone_after = 300;
  powerCycle();
  CHECK(fakefs.has("/msgs") && !fakefs.has("/msgs.tmp") && fakefs.files["/msgs"].size() == 4 * sizeof(Msg));
  CHECK(strstr(Serial.prev, "/msgs: data read as missing") != NULL && strstr(Serial.prev, "read instead and renamed in"));
  CHECK(msgCount() == 3 && strcmp(msgAt(0)->text, "later 0") == 0 && msgAt(1)->status == ST_FAILED);
  CHECK(strcmp(msgsFileFlags(), " gone") == 0 && strcmp(storeNotSaving(), "") == 0);
  CHECK(msgsSaveState().unsaved && msgsSaveState().attempts == 0);   // resave: armed
  fakefs.clearFaults();   // /msgs is the renamed temp file now
  runFor(4800);
  CHECK(msgsSaveState().attempts == 0);
  runFor(400);
  CHECK(msgsSaveState().attempts == 1 && msgsSaveState().completed == 1 && !msgsSaveState().unsaved);
  runFor(60000);
  CHECK(msgsSaveState().attempts == 1);   // exactly once
  std::vector<Msg> f = flashLog();
  CHECK(f.size() == 3 && !fakefs.has("/msgs.tmp") && strcmp(msgsFileFlags(), "") == 0);
  for (size_t i = 0; i < f.size() && i < 3; i++) CHECK(sameBytes(f[i], *msgAt((int)i)));
  powerCycle();
  CHECK(msgCount() == 3 && !msgsSaveState().unsaved && strcmp(msgsFileFlags(), "") == 0);
}

// /msgs whole with a temp file beside it (a rename cut left two names of one file, or a save stopped before removing
// it): the boot reads /msgs, #7 checks it, and exactly one save follows within 5 s, which drops the temp file.
static void testWholeLogBesideTempSavesOnce() {
  freshAll();
  std::vector<Msg> v = logWithGap(1800010400);
  putLog(v);
  fakefs.files["/msgs.tmp"] = fakefs.files["/msgs"];   // two names of one file, as the fake models it
  powerCycle();
  CHECK(msgCount() == 6 && msgAt(1)->status == ST_FAILED && strcmp(msgsFileFlags(), "") == 0);
  CHECK(msgsSaveState().unsaved && strcmp(storeNotSaving(), "") == 0);
  runFor(4800);
  CHECK(msgsSaveState().attempts == 0 && fakefs.has("/msgs.tmp"));
  runFor(60400);
  CHECK(msgsSaveState().attempts == 1 && msgsSaveState().completed == 1 && !fakefs.has("/msgs.tmp"));
  std::vector<Msg> f = flashLog();
  CHECK(f.size() == 6);
  for (size_t i = 0; i < f.size() && i < 6; i++) CHECK(sameBytes(f[i], *msgAt((int)i)));
}

// A save that stopped before its rename (/msgs gone, /msgs.tmp a whole save): the boot renames it in and says so,
// and #7's check runs on what it read. Nothing was lost, so nothing is saved until the log changes (as #7's own
// load, testDamagedRecordsSavedAsLoaded).
static void testRenamedInLogChecked() {
  freshAll();
  std::vector<Msg> v;
  v.push_back(rec(CONV_DM, 1, 0, ST_RECV, 1800010100, "kept"));
  v.push_back(rec(9, 0, 0, ST_RECV, 1800010101, "damaged"));
  v.push_back(rec(CONV_DM, 1, OUT_DEVICE, ST_SENDING, 1800010102, "sending"));
  putLog(v);
  fakefs.files["/msgs.tmp"] = fakefs.files["/msgs"];
  fakefs.files.erase("/msgs");
  powerCycle();
  CHECK(fakefs.has("/msgs") && !fakefs.has("/msgs.tmp") && strcmp(msgsFileFlags(), "") == 0);
  CHECK(strstr(Serial.prev, "/msgs: finished a save that stopped before its rename") != NULL);
  CHECK(msgCount() == 2 && msgAt(1)->status == ST_FAILED && !msgsSaveState().unsaved);
  CHECK(strcmp(storeNotSaving(), "") == 0);
}

// C-N3 fixed by #11 b520c80: the power-off line names what isn't being saved (storeNotSaving, as the status bar's "!"):
// the settings, the quick replies, the log (held, or its save failed).
static void powerOffLine(const char* want) {
  resetPowerOff();
  powerOffScreen();
  CHECK(strcmp(Serial.last, want) == 0);
}
static void testPowerOffLineNamesWhatIsNotSaved() {
  freshAll();
  prefsSave();
  quickSave();   // clean: the last saves completed
  fake_millis = 1000;
  typedDM(0, 1800010500, "saved before power off");
  runFor(5100);
  CHECK(!msgsSaveState().unsaved && msgsSaveState().completed == 1);
  powerOffLine("power off: no unsaved msgs");
  fakefs.write_keep = 10;
  prefsSave();   // e.g. the brightness changed; the flash is full
  CHECK(strcmp(storeNotSaving(), "prefs") == 0 && strcmp(Serial.last, "prefs save failed") == 0);
  powerOffLine("power off: no unsaved msgs; not saving: prefs");
  CHECK(off_saved && screen_not_saved == 0 && msgsSaveState().attempts == 1);
  quickSave();
  powerOffLine("power off: no unsaved msgs; not saving: prefs+replies");
  typedDM(0, 1800010501, "unsaved at power off");
  powerOffLine("power off: msgs NOT saved; not saving: msgs+prefs+replies");
  CHECK(!off_saved && screen_not_saved == 1 && msgsSaveState().attempts == 2);
  fakefs.clearFaults();
  prefsSave();
  quickSave();
  powerOffLine("power off: no unsaved msgs");   // the failed log save was retried at once by storeFlush and completed
  CHECK(msgsSaveState().attempts == 3 && !msgsSaveState().unsaved);
  // the log held since the boot, nothing changed: no unsaved messages, and the log isn't being saved
  std::vector<uint8_t> file = fakefs.files["/msgs"];
  fakefs.stat_fail_path = "/msgs";
  fakefs.stat_fails = 1;
  powerCycle();
  powerOffLine("power off: no unsaved msgs; not saving: msgs");
  CHECK(msgsSaveState().attempts == 0 && screen_not_saved == 0 && fakefs.files["/msgs"] == file);
  fakefs.clearFaults();
}

// ---- ACK update: an ACK marks exactly the record that registered it

// Records of the same message (conversation, sender timestamp, text) loaded from flash: typed failed, the app's, and
// three of unknown direction saved as delivered or sent. A new typed DM with the same key (the clock restarted from
// the same value) gets its ACK: only the new record is marked. Then the app sends the loaded app message again: that
// one (and only that one) is updated and marked by its ACK; repeats of an app channel message count on the app's
// record, never on one of unknown direction.
static void testAckMarksOnlyTheRegisteringRecord() {
  freshAll();
  const uint32_t T = 1772323240;   // the clock's floor + 40 s, after a power-on reset
  std::vector<Msg> v;
  v.push_back(rec(CONV_DM, 0, OUT_DEVICE, ST_FAILED, T, "OK"));
  v.push_back(rec(CONV_DM, 0, OUT_APP, ST_SENT, T, "OK"));
  v.push_back(rec(CONV_DM, 0, 3, ST_ACKED, T, "OK"));
  v.push_back(rec(CONV_DM, 0, 0x7F, ST_SENT, T, "OK"));
  v.push_back(rec(CONV_DM, 0, 0xFF, ST_ACKED, T, "OK"));
  v.push_back(rec(CONV_DM, 0, 0, ST_RECV, T, "OK"));
  v.push_back(rec(CONV_CHANNEL, 4, OUT_APP, ST_SENT, T, "node: hi all"));
  v.push_back(rec(CONV_CHANNEL, 4, 3, ST_SENT, T, "node: hi all"));
  putLog(v);
  powerCycle();
  CHECK(msgCount() == 8);
  CHECK(msgAt(2)->status == ST_FAILED && msgAt(3)->status == ST_FAILED && msgAt(4)->status == ST_FAILED);
  CHECK(msgAt(7)->status == ST_FAILED);   // a channel record of unknown direction
  std::vector<Msg> loaded(msgs, msgs + msgCount());
  fake_millis = 40000;
  // an ACK value an earlier session waited for: nothing in RAM expects it
  CHECK(!ackRecv(sent, fakeAck(T, 0, "OK"), millis()));
  for (int i = 0; i < 8; i++) CHECK(sameBytes(*msgAt(i), loaded[i]));
  Msg* t = sendDM(0, T, "OK");
  CHECK(ackRecv(sent, t->ack, millis()));
  CHECK(msgAt(8)->status == ST_ACKED);
  for (int i = 0; i < 8; i++) CHECK(sameBytes(*msgAt(i), loaded[i]));   // no loaded record promoted
  CHECK(!ackRecv(sent, t->ack, millis()));   // a copy: nothing
  // the app sends the loaded app message again (attempt 1): that record is updated in place and its ACK marks it
  appDM(0, 1, T, "OK");
  CHECK(msgCount() == 9 && msgAt(1)->attempt == 1);
  CHECK(ackRecv(sent, fakeAck(T, 1, "OK"), millis()));
  CHECK(msgAt(1)->status == ST_ACKED);
  for (int i = 2; i < 8; i++) CHECK(sameBytes(*msgAt(i), loaded[i]));
  CHECK(sameBytes(*msgAt(0), loaded[0]));
  // repeats of the app's channel message, sent again: counted on the app's record only
  appChannel(4, T, "hi all");
  CHECK(msgCount() == 9);
  uint8_t h[ECHO_HASH_LEN] = { 1, 2, 3, 4, 5, 6, 7, 8 };
  echoTx(sent, h);
  echoRx(sent, h);
  echoRx(sent, h);
  CHECK(msgAt(6)->attempt == 2 && sameBytes(*msgAt(7), loaded[7]));
  // a later message expecting a value already heard (remembered to its entry's end) is ambiguous: no copy marks it
  appDM(5, 0, T, "OK");   // the same value as the typed DM's attempt 0, heard above
  std::vector<Msg> before(msgs, msgs + msgCount());
  CHECK(ackRecv(sent, t->ack, millis()));   // waited for (the app's), but ambiguous: it marks nothing
  CHECK(msgAt(msgCount() - 1)->status == ST_SENT);
  for (int i = 0; i < msgCount(); i++) CHECK(sameBytes(*msgAt(i), before[i]));
}

int main() {
  testRoundTripEveryKind();
  testDamagedRecordsSavedAsLoaded();
  testAppRetryAfterRebootMerges();
  testRebootFrameSavesAppSendAtOnce();
  testRebootFrameRetriesFailedSave();
  testFactoryResetSavesNothing();
  testRebootSaveKeepsOnlyCopy();
  testHistoryKeptAfterFailedBootRecovery();
  testPowerCutDuringRebootSave();
  testExpiredAckMarksNothing();
  testAmbiguousAckTouchesNoRecord();
  testAmbiguousAckNotRevivedByAppAttempt4();
  testDropsBeforeEviction();
  testLongFileLoadsUpTo96();
  testEvictedRecordsAck();
  testAppAttemptLoggedOnceThroughNesting();
  testRefusedAppSendNotLogged();
  testRebootFrameSavesOnceTapLogsNothing();
  testLoadedRecordsNeverResent();
  testTypedRetriesStopOnlyOnOwnAck();
  testRefusedSavesKeepTheCeiling();
  testRebootSaveRefusedByHoldIsReported();
  testRebootSaveFailureIsReported();
  testCliRebootAndPowerOffSaveOnce();
  testPowerOffTruthful();
  testAckMarksOnlyTheRegisteringRecord();
  testGoneLogHeldNothingWritten();
  testGoneLogTakesWholeTempAndSavesOnce();
  testWholeLogBesideTempSavesOnce();
  testRenamedInLogChecked();
  testPowerOffLineNamesWhatIsNotSaved();
  if (red_failures) printf("  %d RED check(s) failed: documented defects (see the RED comments)\n", red_failures);
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all non-RED checks passed\n");
  return red_failures ? 2 : 0;
}
