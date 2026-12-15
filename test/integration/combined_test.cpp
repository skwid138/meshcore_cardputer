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
  void enable() override { }
  void disable() override { }
  bool isEnabled() const override { return true; }
  bool isConnected() const override { return true; }
  bool isWriteBusy() const override { return false; }
  size_t writeFrame(const uint8_t src[], size_t len) override {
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
static RebootSaveLink<BaseSerialInterface> reboot_save(phone, storeFlush);   // main.cpp:31
static AppSendTap<BaseSerialInterface> app_link(reboot_save, appSent);       // main.cpp:34

// ChatClient::onAppSend (chat_client.cpp:339-352) for a DM: its conversation comes from the key
static void appSent(const AppSend& s) {
  uint8_t conv[CONV_ID_LEN] = {};
  if (!s.dm) return;   // channel messages aren't used here
  logAppSend(sent, s, conv, "node", 1800000000, millis());
}

// MyMesh::checkSerialInterface + handleCmdFrame (MyMesh.cpp:2388-2391, 1132-1176, 1512-1516, 1968-1974 at 81dbae5),
// reduced to a DM send, the reboot and the factory reset. One frame is read and replied to before the next.
struct Engine {
  uint8_t cmd_frame[MAX_FRAME_SIZE + 1] = {};
  int reboots = 0, resets = 0, sends = 0;
  int unsaved_at_reboot = -1;
  void loop() {
    size_t len = app_link.checkRecvFrame(cmd_frame);
    if (len == 0) return;
    if (cmd_frame[0] == 2 && len >= 14) {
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
      SPIFFS.format();   // _store->formatFileSystem(), then board.reboot()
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
  CHECK(msgCount() == 96 && msgAt(0)->sender_ts == 1700000004 && msgAt(95)->sender_ts == 1700000099);
  msgsChanged();
  runFor(5100);
  CHECK(flashLog().size() == 96);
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
  if (red_failures) printf("  %d RED check(s) failed: documented defects (see the RED comments)\n", red_failures);
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all non-RED checks passed\n");
  return red_failures ? 2 : 0;
}
