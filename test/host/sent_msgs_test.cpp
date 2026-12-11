// Host tests for src/sent_msgs.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// The log is a plain array, as store.cpp keeps it; records are made the way ChatClient makes them. All text is
// synthetic.

#include <stdio.h>
#include <string.h>

#include "../../src/sent_msgs.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// ---- the log (store.cpp's msgAdd evicts the busiest conversation's oldest; here simply the oldest)

static Msg msgs[MSG_LOG_SIZE];
static int msg_count;
static int saves_requested;   // msgsChanged() calls: each schedules store.cpp's lazy save
uint32_t msg_seq, msg_added;

int msgCount() { return msg_count; }
Msg* msgAt(int i) { return &msgs[i]; }
void msgsChanged() { saves_requested++; }
static void msgRemove(int i) {
  memmove(&msgs[i], &msgs[i + 1], (msg_count - i - 1) * sizeof(Msg));
  msg_count--;
}
Msg* msgAdd() {
  if (msg_count == MSG_LOG_SIZE) msgRemove(0);
  Msg* m = &msgs[msg_count++];
  memset(m, 0, sizeof(*m));
  msg_seq++;
  msg_added++;
  msgsChanged();
  return m;
}

// The ACK MeshCore expects for a DM is SHA-256 of (sender timestamp, attempt & 3, text) and our public key
// (BaseChatMesh::composeMsgPacket). This stand-in depends on the same things.
static uint32_t fakeAck(uint32_t ts, uint8_t attempt, const char* text) {
  uint32_t h = 0x811c9dc5u ^ ts;
  h = (h ^ (attempt & 3)) * 16777619u;
  for (const char* p = text; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  return h ? h : 1;
}

static void resetLog() {
  msg_count = 0;
  saves_requested = 0;
  msg_seq = msg_added = 0;
  memset(msgs, 0, sizeof(msgs));
}

static void contactConv(uint8_t conv[], int k) {   // convOfContact: CONV_DM, then the contact's key prefix
  conv[0] = CONV_DM;
  for (int b = 0; b < CONV_ID_LEN - 1; b++) conv[1 + b] = (uint8_t)(0x10 * (k + 1) + b);
}

static void channelConv(uint8_t conv[], int c) {   // convOfChannel: CONV_CHANNEL, then the secret's prefix
  conv[0] = CONV_CHANNEL;
  for (int b = 0; b < CONV_ID_LEN - 1; b++) conv[1 + b] = (uint8_t)(0xA0 + c + b);
}

// ---- messages typed here (ChatClient's own sends)

// ChatClient::sendDM + sendDMAttempt: ST_SENDING until ACKed or given up
static Msg* keyboardDM(SentState& st, int to, uint32_t ts, const char* text) {
  Msg* m = msgAdd();
  contactConv(m->conv, to);
  m->ts = m->sender_ts = ts;
  m->out = 1;
  snprintf(m->text, sizeof(m->text), "%s", text);
  m->ack = fakeAck(ts, 0, text);
  m->status = ST_SENDING;
  m->deadline = 5000;
  expectAck(st, *m);
  return m;
}

static void retry(SentState& st, Msg* m) {   // ChatClient::checkDMRetries: the next attempt expects its own ACK
  m->attempt++;
  m->ack = fakeAck(m->sender_ts, m->attempt, m->text);
  expectAck(st, *m);
}

// ChatClient::sendChannel: the engine's "<name>: <text>"
static Msg* keyboardChan(SentState& st, int chan, uint32_t ts, const char* text) {
  Msg* m = msgAdd();
  channelConv(m->conv, chan);
  m->ts = m->sender_ts = ts;
  m->out = 1;
  snprintf(m->text, sizeof(m->text), "Tester: %s", text);
  m->status = ST_SENT;
  echoArm(st, *m);
  return m;
}

static void testKeyboardAcks() {
  resetLog();
  SentState st = {};
  Msg* m = keyboardDM(st, 1, 1800000000, "typed");
  uint32_t a0 = m->ack;
  retry(st, m);
  int saves = saves_requested;
  uint32_t seq = msg_seq;
  CHECK(ackRecv(st, a0));   // the first attempt's ACK, after the retry
  CHECK(msgs[0].status == ST_ACKED && saves_requested > saves && msg_seq > seq);   // saved and redrawn
  CHECK(!ackRecv(st, a0));   // the same ACK again: already used
  seq = msg_seq;
  CHECK(ackRecv(st, msgs[0].ack) && msgs[0].status == ST_ACKED && msg_seq == seq);   // the retry's: no change
  Msg* f = keyboardDM(st, 1, 1800000005, "gave up");
  f->status = ST_FAILED;   // all attempts timed out
  CHECK(ackRecv(st, f->ack));
  CHECK(msgs[1].status == ST_ACKED);   // an ACK after giving up still shows it arrived
  CHECK(!ackRecv(st, 0x12345678) && !ackRecv(st, 0));   // not ours; 0 marks a free entry
  Msg* z = keyboardDM(st, 1, 1800000009, "no ack");
  z->ack = 0;
  int before = st.ack_next;
  expectAck(st, *z);
  CHECK(st.ack_next == before);
  Msg* in = msgAdd();   // a received message with the same conversation, second and text never takes an ACK
  memcpy(in->conv, msgs[0].conv, CONV_ID_LEN);
  in->sender_ts = 1800000000;
  snprintf(in->text, sizeof(in->text), "typed");
  Msg* again = keyboardDM(st, 1, 1800000000, "typed");
  CHECK(findSent(msgs[0].conv, 1800000000, msgTextHash(*in)) == again);
}

// One second can carry two messages to one contact (a quick reply, then a typed one). Before, an ACK marked the
// newest message of that second, whichever it was for.
static void testSameSecond() {
  resetLog();
  SentState st = {};
  Msg* a = keyboardDM(st, 0, 1800000000, "on my way");
  Msg* b = keyboardDM(st, 0, 1800000000, "running late");
  CHECK(ackRecv(st, a->ack));
  CHECK(msgs[0].status == ST_ACKED && msgs[1].status == ST_SENDING);
  CHECK(ackRecv(st, b->ack));
  CHECK(msgs[1].status == ST_ACKED);
  // the same text twice in one second is one packet on air: its ACK is for both
  Msg* c = keyboardDM(st, 0, 1800000001, "ok");
  keyboardDM(st, 0, 1800000001, "ok");
  CHECK(ackRecv(st, c->ack));
  CHECK(msgs[2].status == ST_ACKED && msgs[3].status == ST_ACKED);
  // two texts with the same hash, to one contact in one second, can't be told apart: both are marked (an FNV-1a
  // collision found offline; a bound of about 2^-32 per such pair, accepted)
  Msg* d = keyboardDM(st, 2, 1800000050, "msg thttqjvl");
  keyboardDM(st, 2, 1800000050, "msg idahnixt");
  CHECK(msgTextHash(msgs[4]) == msgTextHash(msgs[5]));
  CHECK(ackRecv(st, d->ack));
  CHECK(msgs[4].status == ST_ACKED && msgs[5].status == ST_ACKED);
}

static void testOneEntryPerAck() {
  resetLog();
  SentState st = {};
  Msg* m = keyboardDM(st, 0, 1800000000, "eight tries");
  for (int a = 1; a < 8; a++) retry(st, m);   // MeshCore's ACK covers attempt & 3: attempts 4-7 repeat 0-3
  int entries = 0;
  for (int i = 0; i < MAX_SENT_ACKS; i++) entries += st.acks[i].ack != 0;
  CHECK(entries == 4);
}

static void testAckTableFull() {
  resetLog();
  SentState st = {};
  for (int i = 0; i <= MAX_SENT_ACKS; i++) {
    char t[16];
    snprintf(t, sizeof(t), "msg %d", i);
    keyboardDM(st, 1, 1800000000 + i, t);
  }
  CHECK(!ackRecv(st, msgs[0].ack));   // its entry was overwritten: not marked (it is retried, as before)
  CHECK(msgs[0].status == ST_SENDING);
  CHECK(ackRecv(st, msgs[1].ack) && msgs[1].status == ST_ACKED);
  for (int i = 2; i < msg_count; i++) CHECK(msgs[i].status == ST_SENDING);
}

static void testEvictedRecord() {
  resetLog();
  SentState st = {};
  uint32_t ack = keyboardDM(st, 0, 1800000000, "pushed out")->ack;
  keyboardDM(st, 1, 1800000001, "stays");
  msgRemove(0);   // a busy channel pushed it out of the log
  CHECK(ackRecv(st, ack));   // expected, but its message is gone: nothing else is marked
  CHECK(msg_count == 1 && msgs[0].status == ST_SENDING);
}

// Repeats of our latest channel message count once its own transmission has given its hash
static void testEchoes() {
  resetLog();
  SentState st = {};
  uint8_t h1[ECHO_HASH_LEN] = { 1, 2, 3, 4, 5, 6, 7, 8 }, h2[ECHO_HASH_LEN] = { 9, 9, 9, 9, 9, 9, 9, 9 };
  keyboardChan(st, 0, 1800000000, "first");
  echoTx(st, h1);
  echoRx(st, h1);
  CHECK(msgs[0].attempt == 1);
  keyboardChan(st, 0, 1800000000, "second");   // the same second
  echoRx(st, h1);   // the first one's repeat before the second is transmitted: counted nowhere (before: on the second)
  CHECK(msgs[0].attempt == 1 && msgs[1].attempt == 0);
  echoTx(st, h2);
  echoTx(st, h1);   // only the first channel packet transmitted after it is it
  echoRx(st, h2);
  echoRx(st, h2);
  echoRx(st, h1);
  CHECK(msgs[1].attempt == 2 && msgs[0].attempt == 1);
  int saves = saves_requested;
  uint32_t seq = msg_seq;
  echoRx(st, h2);
  CHECK(saves_requested > saves && msg_seq > seq);   // saved and redrawn
  // two messages queued before either is transmitted: which packet is which is unknown, so neither counts
  keyboardChan(st, 1, 1800000001, "burst one");
  keyboardChan(st, 1, 1800000001, "burst two");
  CHECK(st.echo == ECHO_OFF);
  echoTx(st, h1);
  echoTx(st, h2);
  echoRx(st, h1);
  echoRx(st, h2);
  CHECK(msgs[2].attempt == 0 && msgs[3].attempt == 0);
  keyboardChan(st, 1, 1800000002, "alone");   // the next one sent on its own counts again
  echoTx(st, h1);
  for (int i = 0; i < 120; i++) echoRx(st, h1);
  CHECK(msgs[4].attempt == 99);
  // the same message twice before it is transmitted: one packet, still counted, on one record
  keyboardChan(st, 1, 1800000003, "twice");
  keyboardChan(st, 1, 1800000003, "twice");
  CHECK(st.echo == ECHO_WAIT_TX);
  echoTx(st, h2);
  echoRx(st, h2);
  CHECK(msgs[5].attempt == 0 && msgs[6].attempt == 1);
  msgRemove(6);   // pushed out of the log: its repeats go to the identical older record
  echoRx(st, h2);
  CHECK(msgs[5].attempt == 1);
  msgRemove(5);
  echoRx(st, h2);   // and with neither left, nowhere
  for (int i = 0; i < msg_count; i++) CHECK(msgs[i].attempt == (i == 0 ? 1 : i == 1 ? 3 : i == 4 ? 99 : 0));
}

// A record read back from flash is not trusted to end its text: hashing it stays inside it
static void testUnterminatedRecord() {
  resetLog();
  msg_count = MSG_LOG_SIZE;
  Msg& last = msgs[MSG_LOG_SIZE - 1];
  last.out = 1;
  memset(last.text, 'x', sizeof(last.text));
  uint32_t h = msgTextHash(last);
  last.text[sizeof(last.text) - 1] = 0;
  CHECK(h != msgTextHash(last));
  CHECK(findSent(last.conv, 0, 12345) == NULL);
}

int main() {
  testKeyboardAcks();
  testSameSecond();
  testOneEntryPerAck();
  testAckTableFull();
  testEvictedRecord();
  testEchoes();
  testUnterminatedRecord();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
