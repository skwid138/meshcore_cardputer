// Host tests for src/sent_msgs.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// The log is a plain array, as store.cpp keeps it; records are made the way ChatClient makes them. All text is
// synthetic.
//
// The phone app's sends: the app (a fake link) talks to a fake companion engine through the real AppSendTap. The
// engine is MeshCore's examples/companion_radio/MyMesh.cpp at the pinned commit reduced to the frames of the
// commands used here, with a stand-in for its ACK hash; it records what it puts on air.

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

// ---- the log, as store.cpp keeps it: appended, and when full the oldest record of the busiest conversation goes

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
  if (msg_count == MSG_LOG_SIZE) {   // store.cpp's msgAdd
    int victim = 0, most = 0;
    for (int i = 0; i < msg_count; i++) {
      int n = 0;
      for (int j = i; j < msg_count; j++) n += memcmp(msgs[j].conv, msgs[i].conv, CONV_ID_LEN) == 0;
      if (n > most) {
        most = n;
        victim = i;
      }
    }
    msgRemove(victim);
  }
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

static uint32_t clock_ms;   // millis(): the ACK table's clock
// How long the next DM attempt waits for its ACK, as MeshCore estimates it (sendMessage's est_timeout). The default
// is a flood attempt at a fast preset: below ACK_LIFETIME_MS / 2, so its entry gets the floor, ACK_LIFETIME_MS.
#define FAST_TIMEOUT_MS 12000
static uint32_t timeout_ms;

static void resetLog() {
  clock_ms = 1000;
  timeout_ms = FAST_TIMEOUT_MS;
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

static int liveEntries(const SentState& st) {   // entries still waited for (not heard): production's expiry, on a copy
  SentState c = st;
  ackExpire(c, clock_ms);
  int n = 0;
  for (int i = 0; i < MAX_SENT_ACKS; i++) n += c.acks[i].ack != 0 && !c.acks[i].heard;
  return n;
}

static void idle(uint64_t ms) { clock_ms = (uint32_t)(clock_ms + ms); }   // millis() runs on (and wraps)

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
  expectAck(st, *m, clock_ms, timeout_ms);
  return m;
}

static void retry(SentState& st, Msg* m) {   // ChatClient::checkDMRetries: the next attempt expects its own ACK
  m->attempt++;
  m->ack = fakeAck(m->sender_ts, m->attempt, m->text);
  expectAck(st, *m, clock_ms, timeout_ms);
}

// ChatClient::sendChannel: the engine's "<name>: <text>"
static Msg* keyboardChan(SentState& st, int chan, uint32_t ts, const char* text) {
  Msg* m = msgAdd();
  channelConv(m->conv, chan);
  m->ts = m->sender_ts = ts;
  m->out = 1;
  snprintf(m->text, sizeof(m->text), "Tester: %s", text);
  m->status = ST_SENT;
  echoArm(st, m);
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
  CHECK(ackRecv(st, a0, clock_ms));   // the first attempt's ACK, after the retry
  CHECK(msgs[0].status == ST_ACKED && saves_requested > saves && msg_seq > seq);   // saved and redrawn
  CHECK(!ackRecv(st, a0, clock_ms));   // the same ACK again: already heard
  seq = msg_seq;
  CHECK(ackRecv(st, msgs[0].ack, clock_ms) && msgs[0].status == ST_ACKED && msg_seq == seq);   // the retry's: no change
  Msg* f = keyboardDM(st, 1, 1800000005, "gave up");
  f->status = ST_FAILED;   // all attempts timed out
  CHECK(ackRecv(st, f->ack, clock_ms));
  CHECK(msgs[1].status == ST_ACKED);   // an ACK after giving up still shows it arrived
  CHECK(!ackRecv(st, 0x12345678, clock_ms) && !ackRecv(st, 0, clock_ms));   // not ours; 0 marks a free entry
  Msg* z = keyboardDM(st, 1, 1800000009, "no ack");
  z->ack = 0;
  int before = liveEntries(st);
  expectAck(st, *z, clock_ms, timeout_ms);
  CHECK(liveEntries(st) == before);   // ACK 0 takes no entry
  Msg* again = keyboardDM(st, 1, 1800000000, "typed");
  Msg* in = msgAdd();   // a received message with the same conversation, second and text is never ours
  memcpy(in->conv, msgs[0].conv, CONV_ID_LEN);
  in->sender_ts = 1800000000;
  snprintf(in->text, sizeof(in->text), "typed");
  CHECK(findSent(msgs[0].conv, 1800000000, msgTextHash(*in)) == again);
  CHECK(ackRecv(st, again->ack, clock_ms));
  CHECK(again->status == ST_ACKED && in->status == ST_RECV);
}

// One second can carry two messages to one contact (a quick reply, then a typed one). Before, an ACK marked the
// newest message of that second, whichever it was for.
static void testSameSecond() {
  resetLog();
  SentState st = {};
  Msg* a = keyboardDM(st, 0, 1800000000, "on my way");
  Msg* b = keyboardDM(st, 0, 1800000000, "running late");
  CHECK(ackRecv(st, a->ack, clock_ms));
  CHECK(msgs[0].status == ST_ACKED && msgs[1].status == ST_SENDING);
  CHECK(ackRecv(st, b->ack, clock_ms));
  CHECK(msgs[1].status == ST_ACKED);
  // the same text twice in one second is the same packet, queued twice: the recipient's ACK value is the same for both
  Msg* c = keyboardDM(st, 0, 1800000001, "ok");
  keyboardDM(st, 0, 1800000001, "ok");
  CHECK(ackRecv(st, c->ack, clock_ms));
  CHECK(msgs[2].status == ST_ACKED && msgs[3].status == ST_ACKED);
  // two texts with the same hash, to one contact in one second, can't be told apart: both are marked (an FNV-1a
  // collision found offline; a bound of about 2^-32 per such pair, accepted)
  Msg* d = keyboardDM(st, 2, 1800000050, "msg thttqjvl");
  keyboardDM(st, 2, 1800000050, "msg idahnixt");
  CHECK(msgTextHash(msgs[4]) == msgTextHash(msgs[5]));
  CHECK(ackRecv(st, d->ack, clock_ms));
  CHECK(msgs[4].status == ST_ACKED && msgs[5].status == ST_ACKED);
  // the same text to two contacts in one second: they send back the same ACK value, which doesn't say who sent it
  Msg* e = keyboardDM(st, 0, 1800000070, "same to both");
  keyboardDM(st, 1, 1800000070, "same to both");
  CHECK(ackRecv(st, e->ack, clock_ms));
  CHECK(msgs[6].status == ST_SENDING && msgs[7].status == ST_SENDING);   // neither: both are retried, as unanswered
  CHECK(!ackRecv(st, e->ack, clock_ms));   // nor by a later copy
  // one ACK value for two different messages (another second, or another text) can only be a hash collision, and
  // is treated the same way: whose it is can't be told
  Msg* f = keyboardDM(st, 0, 1800000080, "first of two");
  Msg* g = msgAdd();
  *g = *f;
  g->sender_ts = 1800000081;
  expectAck(st, *g, clock_ms, timeout_ms);
  CHECK(ackRecv(st, f->ack, clock_ms) && f->status == ST_SENDING && g->status == ST_SENDING);
  Msg* x = keyboardDM(st, 0, 1800000090, "one text");
  Msg* y = msgAdd();
  *y = *x;
  snprintf(y->text, sizeof(y->text), "another text");
  expectAck(st, *y, clock_ms, timeout_ms);
  CHECK(ackRecv(st, x->ack, clock_ms) && x->status == ST_SENDING && y->status == ST_SENDING);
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
  CHECK(!ackRecv(st, msgs[0].ack, clock_ms));   // its entry was overwritten: not marked (it is retried, as before)
  CHECK(msgs[0].status == ST_SENDING);
  CHECK(ackRecv(st, msgs[1].ack, clock_ms) && msgs[1].status == ST_ACKED);
  for (int i = 2; i < msg_count; i++) CHECK(msgs[i].status == ST_SENDING);
}

// The ACK value two contacts may send back is recognised when the second entry is made, and stays so: once one entry
// is overwritten (a full table), the other still marks nothing (before this, it took the ACK, whichever contact sent
// it).
static void testAmbiguityOutlivesEviction() {
  resetLog();
  SentState st = {};
  Msg* e = keyboardDM(st, 0, 1800000070, "same to both");
  Msg* f = keyboardDM(st, 1, 1800000070, "same to both");
  CHECK(e->ack == f->ack);
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {   // e's entry overwritten: f's holds the value (and has more time)
    clock_ms += 1000;
    keyboardDM(st, 2, 1800000100 + i, "later");
  }
  CHECK(ackRecv(st, e->ack, clock_ms));   // one we expected, but either contact may have sent it
  CHECK(e->status == ST_SENDING && f->status == ST_SENDING);
  CHECK(!ackRecv(st, e->ack, clock_ms));   // and no later copy marks one either
  // the same text to one contact only, in another second, is not ambiguous
  Msg* g = keyboardDM(st, 0, 1800000200, "same to both");
  CHECK(ackRecv(st, g->ack, clock_ms) && g->status == ST_ACKED);
}

// Both entries are marked: whichever goes first (here the newer one, after the older one's attempt went out again),
// the other still marks nothing.
static void testAmbiguityKeptByEither() {
  resetLog();
  SentState st = {};
  Msg* e = keyboardDM(st, 0, 1800000070, "same to both");
  clock_ms += 1000;
  Msg* f = keyboardDM(st, 1, 1800000070, "same to both");
  clock_ms += 1000;
  expectAck(st, *e, clock_ms, timeout_ms);   // e's attempt again: its entry is now the newer one
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {   // f's entry, now the one with less time left, is overwritten
    clock_ms += 1000;
    keyboardDM(st, 2, 1800000100 + i, "later");
  }
  CHECK(ackRecv(st, e->ack, clock_ms) && e->status == ST_SENDING && f->status == ST_SENDING);
}

// A full table (every entry kept) overwrites the oldest entry.
static void testFullTableOverwritesOldest() {
  resetLog();
  SentState st = {};
  Msg* m[MAX_SENT_ACKS + 1];
  for (int i = 0; i <= MAX_SENT_ACKS; i++) {
    char t[16];
    snprintf(t, sizeof(t), "msg %d", i);
    m[i] = keyboardDM(st, 1, 1800000000 + i, t);
    clock_ms += 1000;
  }
  Msg* none = msgAdd();   // a DM attempt with no ACK value
  contactConv(none->conv, 2);
  none->out = 1;
  none->sender_ts = 1800000100;
  none->status = ST_SENDING;
  expectAck(st, *none, clock_ms, timeout_ms);   // expects nothing: takes no entry, even from a full table
  CHECK(liveEntries(st) == MAX_SENT_ACKS);
  CHECK(!ackRecv(st, m[0]->ack, clock_ms));   // the oldest was overwritten
  for (int i = 1; i <= MAX_SENT_ACKS; i++) CHECK(ackRecv(st, m[i]->ack, clock_ms));
}

// The same, when the second entry is the one that overwrites the first (the table is full and it is the oldest).
static void testAmbiguousWhenOverwriting() {
  resetLog();
  SentState st = {};
  Msg* e = keyboardDM(st, 0, 1800000070, "same to both");
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {
    clock_ms += 1000;
    keyboardDM(st, 2, 1800000100 + i, "later");
  }
  Msg* f = keyboardDM(st, 1, 1800000070, "same to both");   // takes e's entry
  CHECK(e->ack == f->ack);
  CHECK(ackRecv(st, f->ack, clock_ms) && e->status == ST_SENDING && f->status == ST_SENDING);
}

// An entry of an attempt that waits up to 5 minutes (all of these) is kept ACK_LIFETIME_MS after the attempt went
// out, then matches nothing: a stale entry can't mark a message long after it was sent (by a late copy or another
// node's ACK with the same value).
static void testAckExpires() {
  resetLog();
  SentState st = {};
  Msg* m = keyboardDM(st, 0, 1800000000, "expires");
  Msg* n = keyboardDM(st, 1, 1800000001, "expires too");
  Msg* o = keyboardDM(st, 2, 1800000002, "five minutes late");
  clock_ms += 300000;   // past the slowest preset's three attempts
  CHECK(ackRecv(st, o->ack, clock_ms) && o->status == ST_ACKED);
  clock_ms += ACK_LIFETIME_MS - 300000 - 1;
  CHECK(ackRecv(st, m->ack, clock_ms) && m->status == ST_ACKED);   // late, but in time: [ok]
  clock_ms += 1;
  CHECK(!ackRecv(st, n->ack, clock_ms) && n->status == ST_SENDING);   // too late: not ours any more
  CHECK(liveEntries(st) == 0);
}

// The same attempt again (attempts 4-7 repeat the ACKs of 0-3, an app retry) goes on air again: its entry is kept for
// the lifetime from then.
static void testRepeatedAttemptRenews() {
  resetLog();
  SentState st = {};
  Msg* m = keyboardDM(st, 0, 1800000000, "renewed");
  uint32_t a0 = m->ack;
  for (int a = 1; a < 4; a++) retry(st, m);
  clock_ms += ACK_LIFETIME_MS / 2;
  retry(st, m);   // attempt 4: attempt 0's ACK again
  CHECK(m->ack == a0);
  clock_ms += ACK_LIFETIME_MS / 2 + 1000;   // attempts 1-3 have expired, attempt 0's entry has not
  CHECK(liveEntries(st) == 1);
  CHECK(ackRecv(st, a0, clock_ms) && m->status == ST_ACKED);
}

// Free and expired entries are taken before a live one is overwritten, then heard ones, and when all are waited for
// the oldest goes.
static void testExpiredEntriesReusedFirst() {
  resetLog();
  SentState st = {};
  Msg* old[MAX_SENT_ACKS];
  for (int i = 0; i < MAX_SENT_ACKS; i++) {
    char t[16];
    snprintf(t, sizeof(t), "old %d", i);
    old[i] = keyboardDM(st, 1, 1800000000 + i, t);
    if (i == MAX_SENT_ACKS / 2 - 1) clock_ms += ACK_LIFETIME_MS / 2;   // the first half is older
  }
  clock_ms += ACK_LIFETIME_MS / 2;   // the first half has expired
  for (int i = 0; i < MAX_SENT_ACKS / 2; i++) {
    char t[16];
    snprintf(t, sizeof(t), "new %d", i);
    keyboardDM(st, 2, 1800001000 + i, t);
  }
  for (int i = MAX_SENT_ACKS / 2; i < MAX_SENT_ACKS; i++) CHECK(ackRecv(st, old[i]->ack, clock_ms));   // all kept
  CHECK(liveEntries(st) == MAX_SENT_ACKS / 2);
  Msg* x = keyboardDM(st, 3, 1800002000, "fills up");   // a heard one makes room (the old ones were used)
  CHECK(liveEntries(st) == MAX_SENT_ACKS / 2 + 1 && ackRecv(st, x->ack, clock_ms));
}

// The wrap and long-uptime probes below run with an entry of the shortest lifetime (the floor) and of the longest
// (an attempt that waits as long as the bound allows).
static const uint32_t PROBE_TIMEOUTS[] = { FAST_TIMEOUT_MS, ACK_LIFETIME_MAX_MS / 2 };

// millis() wraps every 49.7 days: an entry made just before is kept its lifetime and no longer.
static void testLifetimeAcrossWrap() {
  for (uint32_t t : PROBE_TIMEOUTS) {
    resetLog();
    timeout_ms = t;
    uint32_t life = ackLifetime(t);
    clock_ms = 0xFFFFFFFFu - 1000;
    SentState st = {};
    Msg* m = keyboardDM(st, 0, 1800000000, "wraps");
    Msg* n = keyboardDM(st, 1, 1800000001, "wraps too");
    clock_ms += life - 1;
    CHECK(ackRecv(st, m->ack, clock_ms));
    clock_ms += 1;
    CHECK(!ackRecv(st, n->ack, clock_ms));
  }
}

// An entry left alone after it expired stays expired, however long the uptime: with a signed comparison it matched
// again 2^31 ms (24.9 days) after expiry, and a DM given up long before showed [ok].
static void testExpiredStaysExpired() {
  for (uint32_t t : PROBE_TIMEOUTS) {
    resetLog();
    timeout_ms = t;
    SentState st = {};
    Msg* m = keyboardDM(st, 0, 1800000000, "given up");
    m->status = ST_FAILED;
    idle(ackLifetime(t));
    CHECK(!ackRecv(st, 0x12345678, clock_ms));   // some other ACK heard: nothing matches
    idle(0x80000000u);   // 24.9 days later, nothing sent in between
    CHECK(liveEntries(st) == 0);
    CHECK(!ackRecv(st, m->ack, clock_ms) && m->status == ST_FAILED);
  }
}

// The same after a long idle with a full table: the stale entries are free, so two new DMs both keep their entries
// (with a signed comparison the 15 stale ones looked live and newer, and the second DM overwrote the first's entry).
static void testLongIdleKeepsNewEntries() {
  for (uint32_t t : PROBE_TIMEOUTS) {
    resetLog();
    timeout_ms = t;
    SentState st = {};
    Msg* old[MAX_SENT_ACKS];
    for (int i = 0; i < MAX_SENT_ACKS; i++) {
      char text[16];
      snprintf(text, sizeof(text), "old %d", i);
      old[i] = keyboardDM(st, 1, 1800000000 + i, text);
    }
    CHECK(ackRecv(st, old[0]->ack, clock_ms));   // one delivered: its entry is heard
    idle(0x80000000ull + ackLifetime(t) + 5000);  // the other 15 expired 24.9 days ago
    timeout_ms = FAST_TIMEOUT_MS;
    Msg* a = keyboardDM(st, 2, 1900000000, "to one contact");
    idle(2000);
    Msg* b = keyboardDM(st, 3, 1900000002, "to another");
    CHECK(ackRecv(st, a->ack, clock_ms) && a->status == ST_ACKED);
    CHECK(ackRecv(st, b->ack, clock_ms) && b->status == ST_ACKED);
    for (int i = 1; i < MAX_SENT_ACKS; i++) CHECK(!ackRecv(st, old[i]->ack, clock_ms));
  }
}

// An expired entry is freed (the next DM, the next ACK heard, or ChatClient::loop's sweep), so nothing matches it
// later: the time-left window alone would see an entry untouched for 2^32 ms less the longest lifetime (48.7 days) as
// live again.
static void testExpiredEntryFreed() {
  for (uint32_t t : PROBE_TIMEOUTS)
    for (int how = 0; how < 3; how++) {
      resetLog();
      timeout_ms = t;
      uint32_t life = ackLifetime(t);
      SentState st = {};
      Msg* m = keyboardDM(st, 0, 1800000000, "long ago");
      m->status = ST_FAILED;
      idle(life);
      if (how == 0) ackExpire(st, clock_ms);   // the loop's sweep
      if (how == 1) keyboardDM(st, 1, 1800000700, "another DM")->status = ST_ACKED;
      if (how == 2) CHECK(!ackRecv(st, 0x12345678, clock_ms));   // another node's ACK heard
      for (int i = 0; i < MAX_SENT_ACKS; i++) CHECK(st.acks[i].ack != m->ack);
      idle(0x100000000ull - life / 2);   // millis() is back where m's entry has half its lifetime left
      CHECK(!ackRecv(st, m->ack, clock_ms) && m->status == ST_FAILED);
    }
}

// A full table overwrites the entry with the least time left, wherever it is (here not the first one).
static void testFullTableOverwritesOldestAnywhere() {
  resetLog();
  SentState st = {};
  Msg* m[MAX_SENT_ACKS];
  for (int i = 0; i < MAX_SENT_ACKS; i++) {
    char t[16];
    snprintf(t, sizeof(t), "msg %d", i);
    m[i] = keyboardDM(st, 1, 1800000000 + i, t);
    idle(1000);
  }
  CHECK(ackRecv(st, m[0]->ack, clock_ms));   // the first entry is heard: it makes room first
  Msg* n = keyboardDM(st, 2, 1800000100, "newest");   // takes it
  idle(1000);
  Msg* o = keyboardDM(st, 3, 1800000101, "one more");   // full: overwrites m[1]'s, now the oldest
  CHECK(ackRecv(st, n->ack, clock_ms) && ackRecv(st, o->ack, clock_ms));
  CHECK(!ackRecv(st, m[1]->ack, clock_ms) && m[1]->status == ST_SENDING);
  for (int i = 2; i < MAX_SENT_ACKS; i++) CHECK(ackRecv(st, m[i]->ack, clock_ms));
}

// An expired entry counts for nothing, ambiguity included: a message expecting the ACK value of one that expired is
// not ambiguous, and that ACK marks it (a copy of the expired one's ACK arriving later than its lifetime is then
// taken for the new one: the rule for any ACK heard after the lifetime). The two need the same sender timestamp and
// text more than ACK_LIFETIME_MS apart (an app's timestamp, or our clock stepped back).
static void testExpiredNotAmbiguous() {
  resetLog();
  SentState st = {};
  Msg* e = keyboardDM(st, 0, 1800000070, "same text");
  idle(ACK_LIFETIME_MS);
  Msg* f = keyboardDM(st, 1, 1800000070, "same text");
  CHECK(e->ack == f->ack);
  CHECK(ackRecv(st, f->ack, clock_ms) && f->status == ST_ACKED && e->status == ST_SENDING);
}

// ---- lifetimes that follow the attempt. Timeouts below are MeshCore's (calcFloodTimeoutMillisFor,
// calcDirectTimeoutMillisFor at the pin) for a 160-character DM, with RadioLib 7.7.1's time on air, a 16-symbol
// preamble and CR 4/8 unless noted: estimated here from the formulas, not measured.

#define DIRECT_7_HOPS_SF12_MS   1022500    // direct, 7 hops, SF12, 62.5 kHz: over 10 minutes
#define LONGEST_TIMEOUT_MS      72873584   // direct, 63 hops, SF12, 7 kHz (the engine's extremes): about 20.2 hours

// An entry's lifetime is twice its attempt's own timeout (the wait, then as long again for a late ACK), at least
// ACK_LIFETIME_MS and at most ACK_LIFETIME_MAX_MS, for any timeout (none wraps).
static void testLifetimeOfAttempt() {
  CHECK(ackLifetime(0) == ACK_LIFETIME_MS);
  CHECK(ackLifetime(FAST_TIMEOUT_MS) == ACK_LIFETIME_MS);
  CHECK(ackLifetime(224100) == ACK_LIFETIME_MS);   // flood at SF12, 62.5 kHz, CR 4/5: the floor still covers it
  CHECK(ackLifetime(ACK_LIFETIME_MS / 2) == ACK_LIFETIME_MS);
  CHECK(ackLifetime(ACK_LIFETIME_MS / 2 + 1) == ACK_LIFETIME_MS + 2);
  CHECK(ackLifetime(DIRECT_7_HOPS_SF12_MS) == 2 * DIRECT_7_HOPS_SF12_MS);
  CHECK(ackLifetime(ACK_LIFETIME_MAX_MS / 2 - 1) == ACK_LIFETIME_MAX_MS - 2);
  CHECK(ackLifetime(ACK_LIFETIME_MAX_MS / 2) == ACK_LIFETIME_MAX_MS);
  CHECK(ackLifetime(LONGEST_TIMEOUT_MS) == ACK_LIFETIME_MAX_MS);
  CHECK(ackLifetime(0x80000000u) == ACK_LIFETIME_MAX_MS);   // twice it is 2^32: 0 in 32 bits
  CHECK(ackLifetime(0xFFFFFFFFu) == ACK_LIFETIME_MAX_MS);
  uint32_t prev = 0;
  for (uint64_t t = 0; t <= 0xFFFFFFFFull; t += 0xFFFF) {
    uint32_t life = ackLifetime((uint32_t)t);
    CHECK(life >= ACK_LIFETIME_MS && life <= ACK_LIFETIME_MAX_MS && life >= prev);
    CHECK(life >= t || life == ACK_LIFETIME_MAX_MS);   // never shorter than the wait, unless at the bound
    prev = life;
  }
  // the bound: longer than any attempt the engine can make waits, and far below 2^31 ms (the window's limit)
  CHECK(ACK_LIFETIME_MAX_MS > LONGEST_TIMEOUT_MS && ACK_LIFETIME_MAX_MS <= 0x80000000u / 16);
}

// An attempt that waits longer than ACK_LIFETIME_MS keeps its entry while it waits and as long again: its ACK still
// marks the DM once the floor has passed (with one fixed lifetime the ACK was dropped while the DM still waited for
// it, and a delivered DM was retried and could end [x]).
static void testSlowAttemptKeepsItsAck() {
  resetLog();
  SentState st = {};
  timeout_ms = DIRECT_7_HOPS_SF12_MS;
  Msg* m = keyboardDM(st, 0, 1800000000, "far away");
  Msg* n = keyboardDM(st, 1, 1800000001, "far away too");
  Msg* o = keyboardDM(st, 2, 1800000002, "and too late");
  idle(ACK_LIFETIME_MS);   // past the floor: the attempt is still waiting
  CHECK(ackRecv(st, m->ack, clock_ms) && m->status == ST_ACKED);
  idle(2 * DIRECT_7_HOPS_SF12_MS - ACK_LIFETIME_MS - 1);
  CHECK(ackRecv(st, n->ack, clock_ms) && n->status == ST_ACKED);   // late, but in time
  idle(1);
  CHECK(!ackRecv(st, o->ack, clock_ms) && o->status == ST_SENDING);
  CHECK(liveEntries(st) == 0);
}

// No entry is kept longer than ACK_LIFETIME_MAX_MS, whatever its attempt's timeout (one that twice would wrap
// included).
static void testLifetimeAtTheBound() {
  const uint32_t timeouts[] = { ACK_LIFETIME_MAX_MS / 2, LONGEST_TIMEOUT_MS, ACK_LIFETIME_MAX_MS, 0x80000000u,
                                0xFFFFFFFFu };
  for (uint32_t t : timeouts) {
    resetLog();
    SentState st = {};
    timeout_ms = t;
    Msg* m = keyboardDM(st, 0, 1800000000, "longest");
    Msg* n = keyboardDM(st, 1, 1800000001, "longest too");
    idle(ACK_LIFETIME_MAX_MS - 1);
    CHECK(ackRecv(st, m->ack, clock_ms) && m->status == ST_ACKED);
    idle(1);
    CHECK(!ackRecv(st, n->ack, clock_ms) && n->status == ST_SENDING);
    CHECK(liveEntries(st) == 0);
  }
}

// The same ACK expected again (attempt 4 repeats attempt 0's) is kept for the longer of the two: a short attempt
// doesn't cut a long one's wait, and a long one extends a short one's.
static void testRenewalKeepsTheLongerWait() {
  for (int long_first = 0; long_first < 2; long_first++) {
    resetLog();
    SentState st = {};
    timeout_ms = long_first ? DIRECT_7_HOPS_SF12_MS : FAST_TIMEOUT_MS;
    Msg* m = keyboardDM(st, 0, 1800000000, "renewed");
    uint32_t a0 = m->ack;
    timeout_ms = FAST_TIMEOUT_MS;
    for (int a = 1; a < 4; a++) retry(st, m);
    idle(60000);
    timeout_ms = long_first ? FAST_TIMEOUT_MS : DIRECT_7_HOPS_SF12_MS;
    retry(st, m);   // attempt 4: attempt 0's ACK again
    CHECK(m->ack == a0);
    // until the long attempt's lifetime is over: attempt 0's (made 60 s earlier) or attempt 4's
    idle(2 * DIRECT_7_HOPS_SF12_MS - (long_first ? 60000 : 0) - 1);
    CHECK(liveEntries(st) == 1);   // attempts 1-3 have expired
    clock_ms++;
    CHECK(liveEntries(st) == 0);
    clock_ms--;
    CHECK(ackRecv(st, a0, clock_ms) && m->status == ST_ACKED);
  }
}

// A full table overwrites the entry with the least time left, which with lifetimes of their own need not be the
// oldest: an attempt that waits long keeps its entry over newer ones nearer their end.
static void testFullTableLeastTimeLeft() {
  resetLog();
  SentState st = {};
  timeout_ms = DIRECT_7_HOPS_SF12_MS;
  Msg* slow = keyboardDM(st, 0, 1800000000, "slow");
  timeout_ms = FAST_TIMEOUT_MS;
  Msg* m[MAX_SENT_ACKS - 1];
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {
    idle(1000);
    char t[16];
    snprintf(t, sizeof(t), "msg %d", i);
    m[i] = keyboardDM(st, 1, 1800000010 + i, t);
  }
  Msg* x = keyboardDM(st, 2, 1800000100, "one more");   // full: m[0]'s has the least time left, not slow's
  CHECK(ackRecv(st, slow->ack, clock_ms) && slow->status == ST_ACKED);
  CHECK(!ackRecv(st, m[0]->ack, clock_ms) && m[0]->status == ST_SENDING);
  for (int i = 1; i < MAX_SENT_ACKS - 1; i++) CHECK(ackRecv(st, m[i]->ack, clock_ms));
  CHECK(ackRecv(st, x->ack, clock_ms));
}

static void testEvictedRecord() {
  resetLog();
  SentState st = {};
  uint32_t ack = keyboardDM(st, 0, 1800000000, "pushed out")->ack;
  keyboardDM(st, 1, 1800000001, "stays");
  msgRemove(0);   // pushed out of the full log
  CHECK(ackRecv(st, ack, clock_ms));   // expected, but its message is gone: nothing else is marked
  CHECK(msg_count == 1 && msgs[0].status == ST_SENDING);
}

// ---- records loaded from flash, remembered ACK values

// A record from an earlier session as msgsLoad() leaves it: never ST_SENDING (store.cpp makes that ST_FAILED). The
// log is loaded before anything is sent, so it is older than every record of this session (store.cpp appends, and
// removes a conversation's oldest record first, or the whole conversation).
static Msg* loaded(int to, uint8_t out, uint8_t status, uint32_t ts, const char* text) {
  Msg* m = msgAdd();
  contactConv(m->conv, to);
  m->ts = m->sender_ts = ts;
  m->out = out;
  m->status = status;
  snprintf(m->text, sizeof(m->text), "%s", text);
  m->ack = fakeAck(ts, 2, text);   // its last attempt's
  return m;
}

static Msg* loadedChan(int chan, uint8_t out, uint8_t status, uint32_t ts, const char* text) {
  Msg* m = loaded(0, out, status, ts, text);
  channelConv(m->conv, chan);
  m->ack = 0;
  return m;
}

// The values out takes in a record whose direction is unknown (a damaged record, or another firmware's): the
// record check keeps them as ours and failed. Never marked or counted later.
static const uint8_t UNKNOWN_OUT[] = { 3, 0x7F, 0xFF };

// This session's ACKs mark this session's records only. After a power-on reset the clock starts again from the same
// value until it is set, so a quick reply typed to the same contact at the same uptime second is the same message
// to the ACK (conversation, sender timestamp, text) as one an earlier session sent and saved: before, the new one's
// ACK marked both, and the old failed one showed [ok] though it was never delivered.
static void testLoadedRecordNotAcked() {
  const uint32_t T = 1772323200u + 40;   // the clock's floor (unset) and 40 s of uptime
  for (int how = 0; how < 5; how++) {
    resetLog();
    SentState st = {};
    Msg* failed = loaded(0, OUT_DEVICE, ST_FAILED, T, "OK");
    Msg* app = loaded(0, OUT_APP, ST_SENT, T, "OK");   // the app's, never ACKed either
    Msg* odd[3];
    for (int k = 0; k < 3; k++) odd[k] = loaded(0, UNKNOWN_OUT[k], ST_FAILED, T, "OK");
    Msg* now = keyboardDM(st, 0, T, "OK");
    uint32_t a0 = now->ack;
    Msg* twin = NULL;
    if (how == 1) retry(st, now);                  // the first attempt's ACK after a retry
    if (how == 2) now->status = ST_FAILED;         // after giving up: a late ACK still marks it
    if (how == 3) twin = keyboardDM(st, 0, T, "OK");   // typed twice in the second: one packet, both marked
    uint8_t odd_status = ST_FAILED, app_status = ST_SENT;
    if (how == 4) {   // only typed records are retried: no load leaves another ST_SENDING (a defence)
      odd_status = app_status = ST_SENDING;
      app->status = ST_SENDING;
      for (int k = 0; k < 3; k++) odd[k]->status = ST_SENDING;
    }
    CHECK(ackRecv(st, a0, clock_ms));
    CHECK(now->status == ST_ACKED && (!twin || twin->status == ST_ACKED));
    CHECK(failed->status == ST_FAILED && app->status == app_status);
    for (int k = 0; k < 3; k++) CHECK(odd[k]->status == odd_status);
    CHECK(findSent(now->conv, T, msgTextHash(*now)) == (twin ? twin : now));
  }
}

// The log keeps that order while it is full: store.cpp pushes a conversation's oldest record out first, so the
// loaded records of the message go before this session's, and no ACK reaches one of them on the way.
static void testLoadedPushedOutFirst() {
  const uint32_t T = 1772323200u + 40;
  resetLog();
  SentState st = {};
  loaded(0, OUT_DEVICE, ST_FAILED, T, "OK");
  loaded(0, OUT_APP, ST_SENT, T, "OK");
  for (int k = 0; k < 3; k++) loaded(0, UNKNOWN_OUT[k], ST_FAILED, T, "OK");
  Msg sent = *keyboardDM(st, 0, T, "OK");   // a copy: the record moves as older ones go (deadline 5000 tells it)
  bool gone = false;
  for (int i = 0; i < MSG_LOG_SIZE + 8; i++) {   // the contact's replies fill the log: its conversation is the busiest
    Msg* r = msgAdd();
    contactConv(r->conv, 0);
    r->ts = r->sender_ts = T + 100 + i;
    snprintf(r->text, sizeof(r->text), "reply %d", i);
    expectAck(st, sent, clock_ms, timeout_ms);   // its attempt again: waited for
    CHECK(ackRecv(st, sent.ack, clock_ms));
    int older = 0, session = 0;
    for (int j = 0; j < msg_count; j++) {
      Msg& m = msgs[j];
      if (!m.out) continue;
      if (m.deadline == 5000) {
        session++;
        CHECK(m.status == ST_ACKED);
        m.status = ST_SENDING;
      } else {
        older++;
        CHECK(m.status == (m.out == OUT_APP ? ST_SENT : ST_FAILED));
      }
    }
    CHECK(session == 1 || older == 0);   // the loaded ones go first
    gone |= session == 0;
  }
  CHECK(gone);
}

// An ACK value stays remembered after its ACK came, until the entry's lifetime ends: another message that expects
// the same value (the same text to another contact in the same second) is then ambiguous, so a later copy of the
// first ACK can't mark it. Before, the entry was freed, and a copy marked the other DM delivered and stopped its
// retries.
static void testHeardAckRemembered() {
  resetLog();
  SentState st = {};
  Msg* a = keyboardDM(st, 0, 1800000070, "same to both");
  CHECK(ackRecv(st, a->ack, clock_ms) && a->status == ST_ACKED);
  CHECK(!ackRecv(st, a->ack, clock_ms));   // a copy: already heard, changes nothing
  idle(1000);
  Msg* b = keyboardDM(st, 1, 1800000070, "same to both");
  CHECK(b->ack == a->ack);
  CHECK(ackRecv(st, b->ack, clock_ms));   // a's copy or b's own: whose can't be told
  CHECK(b->status == ST_SENDING && a->status == ST_ACKED);   // b is retried, as unanswered
  CHECK(!ackRecv(st, b->ack, clock_ms) && b->status == ST_SENDING);
  retry(st, b);   // its next attempt expects its own value
  CHECK(ackRecv(st, b->ack, clock_ms) && b->status == ST_ACKED);
}

// After an ambiguous ACK both entries are remembered to their end: a third message expecting the value is ambiguous
// too (before, the entries were dropped and the third took the next copy).
static void testAmbiguousAckRemembered() {
  resetLog();
  SentState st = {};
  Msg* e = keyboardDM(st, 0, 1800000070, "same to all");
  Msg* f = keyboardDM(st, 1, 1800000070, "same to all");
  CHECK(ackRecv(st, e->ack, clock_ms));
  CHECK(!ackRecv(st, e->ack, clock_ms));   // a copy changes nothing
  Msg* g = keyboardDM(st, 2, 1800000070, "same to all");
  CHECK(ackRecv(st, g->ack, clock_ms));
  CHECK(e->status == ST_SENDING && f->status == ST_SENDING && g->status == ST_SENDING);
  CHECK(!ackRecv(st, g->ack, clock_ms));
}

// Heard entries make room before any still waited for: the table keeps as many waiting entries as when an ACK freed
// its entry. So when it is full, a heard value is forgotten first (a bound: a copy is then taken for a later message
// with the same value, as one heard after the lifetime). Ambiguous values are kept longer (testAmbiguousMakeRoomLast).
static void testRememberedMakeRoomFirst() {
  resetLog();
  SentState st = {};
  Msg* m[MAX_SENT_ACKS];
  for (int i = 0; i < MAX_SENT_ACKS; i++) {
    char t[16];
    snprintf(t, sizeof(t), "msg %d", i);
    m[i] = keyboardDM(st, 1, 1800000000 + i, t);
    idle(1000);
  }
  for (int i = MAX_SENT_ACKS / 2; i < MAX_SENT_ACKS; i++) CHECK(ackRecv(st, m[i]->ack, clock_ms));   // the newer half
  CHECK(liveEntries(st) == MAX_SENT_ACKS / 2);
  Msg* n[MAX_SENT_ACKS / 2];
  for (int i = 0; i < MAX_SENT_ACKS / 2; i++) {
    char t[16];
    snprintf(t, sizeof(t), "new %d", i);
    n[i] = keyboardDM(st, 2, 1800000100 + i, t);   // each takes a heard one, oldest first
  }
  for (int i = 0; i < MAX_SENT_ACKS / 2; i++) CHECK(ackRecv(st, m[i]->ack, clock_ms) && m[i]->status == ST_ACKED);
  for (int i = 0; i < MAX_SENT_ACKS / 2; i++) CHECK(ackRecv(st, n[i]->ack, clock_ms));
  // one heard entry and fifteen waiting: a new one takes the heard one, though it has more time left
  resetLog();
  SentState s2 = {};
  Msg* first = keyboardDM(s2, 0, 1800000200, "first");
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {
    idle(1000);
    char t[16];
    snprintf(t, sizeof(t), "wait %d", i);
    m[i] = keyboardDM(s2, 1, 1800000300 + i, t);
  }
  Msg* last = &msgs[msg_count - 1];
  CHECK(ackRecv(s2, last->ack, clock_ms));   // the newest heard
  Msg* x = keyboardDM(s2, 2, 1800000400, "needs room");
  CHECK(ackRecv(s2, first->ack, clock_ms) && first->status == ST_ACKED);   // the oldest waiting one was kept
  CHECK(ackRecv(s2, x->ack, clock_ms));
  CHECK(!ackRecv(s2, last->ack, clock_ms));
  // so the heard value is gone: the same text to another contact in that second is not ambiguous (the bound)
  Msg* y = keyboardDM(s2, 3, last->sender_ts, last->text);
  CHECK(y->ack == last->ack && ackRecv(s2, y->ack, clock_ms) && y->status == ST_ACKED);
  // a heard entry of a long lifetime and fifteen waiting with less time left: the heard one still goes first
  resetLog();
  SentState s3 = {};
  timeout_ms = DIRECT_7_HOPS_SF12_MS;
  Msg* slow = keyboardDM(s3, 0, 1800000500, "slow, answered");
  CHECK(ackRecv(s3, slow->ack, clock_ms));
  timeout_ms = FAST_TIMEOUT_MS;
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {
    idle(1000);
    char t[16];
    snprintf(t, sizeof(t), "fast %d", i);
    m[i] = keyboardDM(s3, 1, 1800000600 + i, t);
  }
  Msg* z = keyboardDM(s3, 2, 1800000700, "needs room");
  for (int i = 0; i < MAX_SENT_ACKS - 1; i++) CHECK(ackRecv(s3, m[i]->ack, clock_ms) && m[i]->status == ST_ACKED);
  CHECK(ackRecv(s3, z->ack, clock_ms));
}

static const SentAck* entryOf(const SentState& st, uint32_t ack) {
  for (int i = 0; i < MAX_SENT_ACKS; i++) {
    if (st.acks[i].ack == ack) return &st.acks[i];
  }
  return NULL;
}

// Every entry the only one of a different ambiguous value: two messages with the same text in one second, one kept 24
// hours, the other's entry ended.
static void fillLoneAmbiguous(SentState& st) {
  for (int r = 0; r < MAX_SENT_ACKS; r++) {
    char t[16];
    snprintf(t, sizeof(t), "lone %d", r);
    timeout_ms = FAST_TIMEOUT_MS;
    keyboardDM(st, 0, 1800000400 + r, t);
    timeout_ms = ACK_LIFETIME_MAX_MS / 2;   // kept 24 hours
    keyboardDM(st, 1, 1800000400 + r, t);
    idle(ACK_LIFETIME_MS);   // the fast one's entry ends
  }
  timeout_ms = FAST_TIMEOUT_MS;
}

// An ambiguous value is the last thing a full table forgets. A new entry takes, of the first kind there is, the one
// with the least time left: one whose ambiguous value another entry also holds (nothing is forgotten), a heard one,
// one still waited for, and last the only entry left of an ambiguous value.
static void testAmbiguousMakeRoomLast() {
  // the pair and fourteen waiting: the first new entry takes one of the pair, the next the oldest waiting one (its
  // ACK is then missed: the cost), though the pair's other entry has less time left
  resetLog();
  SentState st = {};
  Msg* e = keyboardDM(st, 0, 1800000070, "same to both");
  Msg* f = keyboardDM(st, 1, 1800000070, "same to both");
  Msg* m[MAX_SENT_ACKS];
  for (int i = 0; i < MAX_SENT_ACKS - 2; i++) {
    idle(1000);
    char t[16];
    snprintf(t, sizeof(t), "wait %d", i);
    m[i] = keyboardDM(st, 2, 1800000100 + i, t);
  }
  Msg* x = keyboardDM(st, 3, 1800000200, "needs room");
  Msg* y = keyboardDM(st, 3, 1800000201, "needs room too");
  CHECK(!ackRecv(st, m[0]->ack, clock_ms) && m[0]->status == ST_SENDING);
  for (int i = 1; i < MAX_SENT_ACKS - 2; i++) CHECK(ackRecv(st, m[i]->ack, clock_ms) && m[i]->status == ST_ACKED);
  CHECK(ackRecv(st, x->ack, clock_ms) && x->status == ST_ACKED);
  CHECK(ackRecv(st, y->ack, clock_ms) && y->status == ST_ACKED);
  CHECK(ackRecv(st, e->ack, clock_ms) && e->status == ST_SENDING && f->status == ST_SENDING);   // still ambiguous
  // of the pair, the entry with less time left goes: the value stays remembered to the later end (either way round)
  for (int renew_second = 0; renew_second < 2; renew_second++) {
    resetLog();
    SentState s2 = {};
    Msg* a = keyboardDM(s2, 0, 1800000070, "same to both");
    Msg* b = keyboardDM(s2, 1, 1800000070, "same to both");
    idle(60000);
    expectAck(s2, *(renew_second ? b : a), clock_ms, timeout_ms);   // its attempt again: kept a minute longer
    for (int i = 0; i < MAX_SENT_ACKS - 1; i++) {   // one entry of the pair makes room
      idle(1000);
      char t[16];
      snprintf(t, sizeof(t), "wait %d", i);
      keyboardDM(s2, 2, 1800000100 + i, t);
    }
    idle(ACK_LIFETIME_MS - 60000 - (MAX_SENT_ACKS - 1) * 1000);   // the first attempt's lifetime has ended
    Msg* g = keyboardDM(s2, 3, 1800000070, "same to both");   // the same text to a third contact in that second
    CHECK(ackRecv(s2, g->ack, clock_ms) && g->status == ST_SENDING && a->status == ST_SENDING);
  }
  // the pair's other entry in the table's last slot still counts: the entry with less time left goes, not the one
  // in the last slot
  resetLog();
  SentState s5 = {};
  Msg* first = keyboardDM(s5, 0, 1800000070, "same to both");
  for (int i = 0; i < MAX_SENT_ACKS - 2; i++) {
    idle(1000);
    char t[16];
    snprintf(t, sizeof(t), "wait %d", i);
    keyboardDM(s5, 2, 1800000100 + i, t);
  }
  idle(1000);
  keyboardDM(s5, 1, 1800000070, "same to both");   // its lifetime ends 15 s after the first one's
  CHECK(s5.acks[0].ack == first->ack && s5.acks[MAX_SENT_ACKS - 1].ack == first->ack);
  keyboardDM(s5, 3, 1800000200, "needs room");
  idle(ACK_LIFETIME_MS - (MAX_SENT_ACKS - 1) * 1000);   // the first one's lifetime has ended
  Msg* g5 = keyboardDM(s5, 4, 1800000070, "same to both");
  CHECK(ackRecv(s5, g5->ack, clock_ms) && g5->status == ST_SENDING && first->status == ST_SENDING);
  // a heard entry with less time left than the pair: one of the pair goes, the heard value stays remembered
  resetLog();
  SentState s3 = {};
  Msg* h = keyboardDM(s3, 0, 1800000300, "answered");
  CHECK(ackRecv(s3, h->ack, clock_ms) && h->status == ST_ACKED);
  idle(1000);
  keyboardDM(s3, 1, 1800000070, "same to both");
  keyboardDM(s3, 2, 1800000070, "same to both");
  for (int i = 0; i < MAX_SENT_ACKS - 3; i++) {
    idle(1000);
    char t[16];
    snprintf(t, sizeof(t), "wait %d", i);
    keyboardDM(s3, 3, 1800000100 + i, t);
  }
  keyboardDM(s3, 3, 1800000200, "needs room");
  Msg* k = keyboardDM(s3, 1, 1800000300, "answered");   // h's text to another contact in that second
  CHECK(ackRecv(s3, k->ack, clock_ms) && k->status == ST_SENDING);
  // every entry the only one of an ambiguous value: a new attempt still gets an entry (that of the value with the
  // least time left), and the next one takes it, so one attempt waits at a time; that value is forgotten (the bound)
  resetLog();
  SentState s4 = {};
  fillLoneAmbiguous(s4);
  Msg* p = keyboardDM(s4, 2, 1800000500, "first new");
  Msg* q = keyboardDM(s4, 2, 1800000501, "second new");
  CHECK(!ackRecv(s4, p->ack, clock_ms) && p->status == ST_SENDING);
  CHECK(ackRecv(s4, q->ack, clock_ms) && q->status == ST_ACKED);
  Msg* g0 = keyboardDM(s4, 3, 1800000400, "lone 0");
  CHECK(ackRecv(s4, g0->ack, clock_ms) && g0->status == ST_ACKED);
  Msg* g1 = keyboardDM(s4, 3, 1800000401, "lone 1");
  CHECK(ackRecv(s4, g1->ack, clock_ms) && g1->status == ST_SENDING);
  // the same, when the new attempt expects that value itself: it takes the value's own entry and keeps its later end,
  // so nothing is forgotten (before, the value was kept only to the new attempt's end)
  resetLog();
  SentState s6 = {};
  fillLoneAmbiguous(s6);
  const SentAck* v0 = entryOf(s6, fakeAck(1800000400, 0, "lone 0"));
  uint32_t end0 = v0 ? v0->expires : 0;
  Msg* r0 = keyboardDM(s6, 2, 1800000400, "lone 0");   // value 0 again, to a third contact
  v0 = entryOf(s6, r0->ack);
  CHECK(v0 && v0->expires == end0 && end0 != 0);
  CHECK(ackRecv(s6, r0->ack, clock_ms) && r0->status == ST_SENDING);
  idle(ACK_LIFETIME_MS);   // r0's own lifetime has ended
  Msg* t0 = keyboardDM(s6, 3, 1800000400, "lone 0");
  CHECK(ackRecv(s6, t0->ack, clock_ms) && t0->status == ST_SENDING);
  Msg* u = keyboardDM(s6, 3, 1800000600, "unrelated");   // takes value 0's entry: keeps its own lifetime
  idle(ACK_LIFETIME_MS);
  CHECK(!ackRecv(s6, u->ack, clock_ms) && u->status == ST_SENDING);
}

// Remembered and ambiguous entries across millis()'s wrap: still ambiguous after it, and gone at the end of their
// lifetime, after which the value is a new message's alone.
static void testRememberedAcrossWrap() {
  for (uint32_t t : PROBE_TIMEOUTS) {
    resetLog();
    timeout_ms = t;
    uint32_t life = ackLifetime(t);
    clock_ms = 0xFFFFFFFFu - 1000;
    SentState st = {};
    Msg* e = keyboardDM(st, 0, 1800000070, "wrap both");
    Msg* f = keyboardDM(st, 1, 1800000070, "wrap both");
    idle(2000);   // across the wrap
    CHECK(ackRecv(st, e->ack, clock_ms) && e->status == ST_SENDING && f->status == ST_SENDING);
    Msg* g = keyboardDM(st, 2, 1800000070, "wrap both");
    CHECK(ackRecv(st, g->ack, clock_ms) && g->status == ST_SENDING);
    idle(life - 2001);   // e's and f's last millisecond; g's has 2 s more
    CHECK(liveEntries(st) == 0);   // all heard
    Msg* h = keyboardDM(st, 3, 1800000070, "wrap both");
    CHECK(ackRecv(st, h->ack, clock_ms) && h->status == ST_SENDING);
    idle(life);   // all gone
    Msg* k = keyboardDM(st, 4, 1800000070, "wrap both");
    CHECK(ackRecv(st, k->ack, clock_ms) && k->status == ST_ACKED);
  }
}

// Entries of different lifetimes: the ambiguity is remembered while either entry is kept, whichever ends first, and
// a message renewing its entry (the same attempt again) stays ambiguous.
static void testRememberedMixedLifetimes() {
  for (int slow_first = 0; slow_first < 2; slow_first++) {
    resetLog();
    SentState st = {};
    timeout_ms = slow_first ? DIRECT_7_HOPS_SF12_MS : FAST_TIMEOUT_MS;
    Msg* e = keyboardDM(st, 0, 1800000070, "mixed");
    timeout_ms = slow_first ? FAST_TIMEOUT_MS : DIRECT_7_HOPS_SF12_MS;
    Msg* f = keyboardDM(st, 1, 1800000070, "mixed");
    Msg* fast = slow_first ? f : e;
    idle(60000);
    CHECK(ackRecv(st, e->ack, clock_ms));
    idle(ACK_LIFETIME_MS);   // the fast one's entry has ended, the slow one's is remembered
    timeout_ms = FAST_TIMEOUT_MS;
    expectAck(st, *fast, clock_ms, timeout_ms);   // the fast one's attempt again (attempt 4 repeats 0)
    CHECK(ackRecv(st, fast->ack, clock_ms) && e->status == ST_SENDING && f->status == ST_SENDING);
    Msg* g = keyboardDM(st, 2, 1800000070, "mixed");
    CHECK(ackRecv(st, g->ack, clock_ms) && g->status == ST_SENDING);
    idle(2 * DIRECT_7_HOPS_SF12_MS);   // every entry has ended
    Msg* h = keyboardDM(st, 3, 1800000070, "mixed");
    CHECK(ackRecv(st, h->ack, clock_ms) && h->status == ST_ACKED);
  }
}

// The lifetime bound over a long uptime rests on ChatClient::loop freeing expired entries on every pass
// (ackExpire): with a sweep every minute for longer than one wrap, no entry matches again, waiting, heard or
// ambiguous, and new ones match.
static void testSweepOverLongUptime() {
  for (uint32_t t : PROBE_TIMEOUTS) {
    resetLog();
    timeout_ms = t;
    SentState st = {};
    Msg* waiting = keyboardDM(st, 0, 1800000000, "never answered");
    Msg* heard = keyboardDM(st, 1, 1800000001, "answered");
    Msg* e = keyboardDM(st, 2, 1800000002, "same to both");
    Msg* f = keyboardDM(st, 3, 1800000002, "same to both");
    CHECK(ackRecv(st, heard->ack, clock_ms) && ackRecv(st, e->ack, clock_ms));
    waiting->status = e->status = f->status = ST_FAILED;
    heard->status = ST_SENT;   // so that a match would show
    for (uint64_t total = 0; total < (1ull << 32) + 20 * 60000ull; total += 60000) {
      idle(60000);
      ackExpire(st, clock_ms);
    }
    CHECK(!ackRecv(st, waiting->ack, clock_ms) && !ackRecv(st, heard->ack, clock_ms) && !ackRecv(st, e->ack, clock_ms));
    CHECK(waiting->status == ST_FAILED && heard->status == ST_SENT && e->status == ST_FAILED && f->status == ST_FAILED);
    timeout_ms = FAST_TIMEOUT_MS;
    Msg* a = keyboardDM(st, 4, 1900000000, "fresh");
    Msg* b = keyboardDM(st, 5, 1800000002, "same to both");   // the old ambiguous value, long gone
    CHECK(ackRecv(st, a->ack, clock_ms) && a->status == ST_ACKED);
    CHECK(ackRecv(st, b->ack, clock_ms) && b->status == ST_ACKED);
  }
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
  keyboardChan(st, 2, 1800000003, "twice");
  keyboardChan(st, 2, 1800000003, "twice");
  CHECK(st.echo == ECHO_WAIT_TX);
  echoTx(st, h2);
  echoRx(st, h2);
  CHECK(msgs[5].attempt == 0 && msgs[6].attempt == 1);
  msgRemove(5);   // the older one pushed out (its conversation's oldest goes first): repeats still count on the newer
  echoRx(st, h2);
  CHECK(msgs[5].attempt == 2);
  msgRemove(5);
  echoRx(st, h2);   // and with neither left, nowhere
  for (int i = 0; i < msg_count; i++) CHECK(msgs[i].attempt == (i == 0 ? 1 : i == 1 ? 3 : i == 4 ? 99 : 0));
}

// "The same message again" (one packet, keep waiting for it) is the same channel, second and text
static void testEchoSameMessage() {
  resetLog();
  SentState st = {};
  keyboardChan(st, 0, 1800000000, "hello");
  keyboardChan(st, 0, 1800000001, "hello");   // the next second: another packet
  CHECK(st.echo == ECHO_OFF);
  echoIdle(st);   // both went out
  keyboardChan(st, 0, 1800000002, "hello");
  keyboardChan(st, 1, 1800000002, "hello");   // another channel: another packet
  CHECK(st.echo == ECHO_OFF);
  echoIdle(st);
  keyboardChan(st, 0, 1800000003, "hello");
  keyboardChan(st, 0, 1800000003, "hello");   // the same packet
  CHECK(st.echo == ECHO_WAIT_TX);
}

// While channel packets of ours are still queued, a new message's transmission can't be told from theirs (the queue
// goes by priority and drops packets when full): nothing is counted until the engine's queue has emptied
static void testEchoQueued() {
  resetLog();
  SentState st = {};
  uint8_t h[10][ECHO_HASH_LEN];
  for (int i = 0; i < 10; i++) memset(h[i], 0x30 + i, ECHO_HASH_LEN);
  keyboardChan(st, 0, 1800000000, "A");
  keyboardChan(st, 0, 1800000000, "B");
  echoTx(st, h[0]);                          // A goes out, B is still queued
  keyboardChan(st, 0, 1800000001, "C");
  echoTx(st, h[1]);                          // B goes out: not C
  echoRx(st, h[1]);
  echoTx(st, h[2]);
  echoRx(st, h[2]);
  CHECK(msgs[0].attempt == 0 && msgs[1].attempt == 0 && msgs[2].attempt == 0);   // nothing counted, nothing wrong
  keyboardChan(st, 0, 1800000002, "D");      // the queue had emptied: on its own again
  echoTx(st, h[3]);
  echoRx(st, h[3]);
  CHECK(msgs[3].attempt == 1);
  // a burst, its first goes out, then the first again (an app retry) while the second waits
  keyboardChan(st, 1, 1800000003, "E");
  keyboardChan(st, 1, 1800000003, "F");
  echoTx(st, h[4]);
  keyboardChan(st, 1, 1800000003, "E");
  echoTx(st, h[5]);
  echoTx(st, h[4]);
  echoRx(st, h[4]);
  echoRx(st, h[5]);
  CHECK(msgs[4].attempt == 0 && msgs[5].attempt == 0 && msgs[6].attempt == 0);
  // a packet that never goes out (dropped from a full queue): once the engine has nothing left to send, the wait ends
  keyboardChan(st, 1, 1800000004, "G");
  echoIdle(st);
  CHECK(st.echo == ECHO_OFF);
  keyboardChan(st, 1, 1800000005, "H");
  CHECK(st.echo == ECHO_WAIT_TX);
  echoTx(st, h[6]);
  echoRx(st, h[6]);
  CHECK(msgs[7].attempt == 0 && msgs[8].attempt == 1);
  // a channel packet of ours that isn't logged is another packet in the queue, even with nothing else queued: a
  // message that never went out, then such a packet, then that message again
  Msg* k = keyboardChan(st, 1, 1800000008, "K");
  echoIdle(st);   // K was dropped
  echoArm(st, NULL);
  echoArm(st, k);
  CHECK(st.echo == ECHO_OFF);
  echoTx(st, h[1]);   // the unlogged packet
  echoTx(st, h[2]);   // K
  echoRx(st, h[1]);
  echoRx(st, h[2]);
  CHECK(k->attempt == 0);
  Msg* i = keyboardChan(st, 1, 1800000006, "I");   // and one queued after a message
  echoArm(st, NULL);
  CHECK(st.echo == ECHO_OFF);
  echoTx(st, h[7]);
  echoTx(st, h[8]);
  echoRx(st, h[7]);
  CHECK(i->attempt == 0);
  // while counting, an unlogged packet or an empty queue changes nothing
  Msg* j = keyboardChan(st, 1, 1800000007, "J");
  echoTx(st, h[9]);
  echoArm(st, NULL);
  echoTx(st, h[0]);
  echoIdle(st);
  echoRx(st, h[9]);
  CHECK(j->attempt == 1 && st.echo == ECHO_COUNT);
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

// ---- the phone app's sends. The link: MeshCore's BaseSerialInterface (src/helpers/BaseSerialInterface.h at the
// pin), the same virtuals

class Link {
protected:
  Link() { }

public:
  virtual void enable() = 0;
  virtual void disable() = 0;
  virtual bool isEnabled() const = 0;
  virtual bool isConnected() const = 0;
  virtual void loop() { }
  virtual bool isWriteBusy() const = 0;
  virtual size_t writeFrame(const uint8_t src[], size_t len) = 0;
  virtual size_t checkRecvFrame(uint8_t dest[]) = 0;
};

struct Frame { uint8_t buf[APP_FRAME_MAX]; size_t len; };

// The phone app's side. Bluetooth refuses a write when disconnected or when its 4-frame send queue is full
// (SerialBLEInterface::writeFrame returns 0): accept_writes = false.
class FakeApp : public Link {
public:
  Frame in[8];      // commands not read yet (a ring)
  int in_head = 0, in_n = 0;
  Frame out[64];    // the latest frames the engine wrote, as they arrived here (a ring); out_n counts them all
  int out_n = 0;
  bool enabled = false, connected = true, busy = false, accept_writes = true;
  int loops = 0;
  void enable() override { enabled = true; }
  void disable() override { enabled = false; }
  bool isEnabled() const override { return enabled; }
  bool isConnected() const override { return connected; }
  void loop() override { loops++; }
  bool isWriteBusy() const override { return busy; }
  size_t writeFrame(const uint8_t src[], size_t len) override {
    Frame& f = out[out_n++ % 64];
    memcpy(f.buf, src, len);
    f.len = len;
    return accept_writes ? len : 0;
  }
  size_t checkRecvFrame(uint8_t dest[]) override {
    if (in_head == in_n) return 0;
    const Frame& f = in[in_head++ % 8];
    memcpy(dest, f.buf, f.len);
    return f.len;
  }
  void send(const uint8_t* f, size_t len) {
    Frame& q = in[in_n++ % 8];
    memcpy(q.buf, f, len);
    q.len = len;
  }
  const Frame& last() const { return out[(out_n - 1) % 64]; }
};

// The engine

struct Tx { bool dm; uint8_t attempt; uint32_t ts; int to; char text[200]; };   // a packet the engine queued to send

class FakeEngine {
public:
  Link* serial = NULL;
  uint8_t cmd_frame[APP_FRAME_MAX + 1];   // as MyMesh: MAX_FRAME_SIZE + 1
  uint8_t out_frame[APP_FRAME_MAX + 1];
  uint8_t keys[4][32];
  int nkeys = 0;
  char node_name[32];
  uint8_t secrets[8][16];
  Tx tx[128];   // a ring; ntx counts every packet queued (the radio sends each at most once)
  int ntx = 0;
  bool replies = true;   // false: reads a command and writes nothing (to test a command left without a reply)
  uint32_t rtc = 1800000000;
  uint32_t est_timeout = FAST_TIMEOUT_MS;   // what sendMessage estimates for each DM attempt (RESP_CODE_SENT 6-9)

  // MyMesh::checkSerialInterface
  void loop() {
    size_t len = serial->checkRecvFrame(cmd_frame);
    if (len > 0 && replies) handleCmdFrame(len);
  }
  void writeErr(uint8_t code) {
    uint8_t b[2] = { 1, code };
    serial->writeFrame(b, 2);
  }
  void writeOK() {
    uint8_t b[1] = { 0 };
    serial->writeFrame(b, 1);
  }
  int lookup(const uint8_t* prefix) {   // BaseChatMesh::lookupContactByPubKey(prefix, 6): the first match
    for (int i = 0; i < nkeys; i++) if (memcmp(keys[i], prefix, 6) == 0) return i;
    return -1;
  }
  // MyMesh::handleCmdFrame, MyMesh.cpp:1132-1197 at the pin, plus three unrelated commands
  void handleCmdFrame(size_t len) {
    if (cmd_frame[0] == 2 && len >= 14) {
      int i = 1;
      uint8_t txt_type = cmd_frame[i++];
      uint8_t attempt = cmd_frame[i++];
      uint32_t ts;
      memcpy(&ts, &cmd_frame[i], 4);
      i += 4;
      int to = lookup(&cmd_frame[i]);
      i += 6;
      if (to >= 0 && (txt_type == 0 || txt_type == 1 || txt_type == 3)) {
        char* text = (char*)&cmd_frame[i];
        text[len - i] = 0;
        uint32_t ack = 0;
        bool ok = true;
        int tlen = (int)strlen(text);
        if (txt_type != 0) {
          ts = rtc;   // CLI: the node's clock, no ACK
        } else if (tlen > 160 || (attempt > 3 && tlen > 158)) {
          ok = false;   // composeMsgPacket refuses it
        } else {
          ack = fakeAck(ts, attempt, text);
        }
        if (!ok) {
          writeErr(3);
          return;
        }
        Tx& t = tx[ntx++ % 128];
        t.dm = true;
        t.attempt = attempt;
        t.ts = ts;
        t.to = to;
        snprintf(t.text, sizeof(t.text), "%s", text);
        out_frame[0] = 6;
        out_frame[1] = 1;   // flood
        memcpy(&out_frame[2], &ack, 4);
        memcpy(&out_frame[6], &est_timeout, 4);
        serial->writeFrame(out_frame, 10);
      } else {
        writeErr(to < 0 ? 2 : 1);
      }
    } else if (cmd_frame[0] == 3) {
      if (len < 7) {   // the pinned engine has no such check (it would read past the frame); upstream main does
        writeErr(6);
        return;
      }
      uint8_t txt_type = cmd_frame[1], idx = cmd_frame[2];
      uint32_t ts;
      memcpy(&ts, &cmd_frame[3], 4);
      if (txt_type != 0) {
        writeErr(1);
      } else if (idx < 8) {   // getChannel: any index below MAX_GROUP_CHANNELS
        sendGroupMessage(ts, (const char*)&cmd_frame[7], (int)len - 7);
        writeOK();
      } else {
        writeErr(2);
      }
    } else if (cmd_frame[0] == 5) {   // CMD_GET_DEVICE_TIME -> RESP_CODE_CURR_TIME
      out_frame[0] = 9;
      memcpy(&out_frame[1], &rtc, 4);
      serial->writeFrame(out_frame, 5);
    } else if (cmd_frame[0] == 32) {   // CMD_SET_CHANNEL -> OK, like an accepted channel message
      writeOK();
    } else if (cmd_frame[0] == 10) {   // CMD_SYNC_NEXT_MESSAGE -> RESP_CODE_NO_MORE_MESSAGES
      out_frame[0] = 10;
      serial->writeFrame(out_frame, 1);
    } else {
      writeErr(1);
    }
  }
  // BaseChatMesh::sendGroupMessage: "<name>: <text>", the text cut so the whole is at most MAX_TEXT_LEN
  void sendGroupMessage(uint32_t ts, const char* text, int text_len) {
    char temp[5 + 160 + 32];
    snprintf(temp, sizeof(temp), "%s: ", node_name);   // sprintf in MeshCore
    int prefix_len = (int)strlen(temp);
    if (text_len + prefix_len > 160) text_len = 160 - prefix_len;
    memcpy(&temp[prefix_len], text, text_len);
    temp[prefix_len + text_len] = 0;
    Tx& t = tx[ntx++ % 128];
    t.dm = false;
    t.attempt = 0;
    t.ts = ts;
    t.to = -1;
    memcpy(t.text, temp, prefix_len + text_len + 1);
  }
};

// Everything together: what ChatClient::onAppSend does, minus MeshCore

struct World;
static World* W;

struct World {
  FakeApp app;
  FakeEngine engine;
  AppSendTap<Link> tap;
  SentState st;
  uint32_t now = 1800000100;
  int sent_calls = 0;
  World() : tap(app, sent) {
    memset(&st, 0, sizeof(st));
    resetLog();
    memset(engine.cmd_frame, 'Z', sizeof(engine.cmd_frame));   // whatever an earlier frame left: never a NUL
    engine.serial = &tap;
    tap.enable();
    snprintf(engine.node_name, sizeof(engine.node_name), "Tester");
    for (int k = 0; k < 4; k++) for (int b = 0; b < 32; b++) engine.keys[k][b] = (uint8_t)(0x10 * (k + 1) + b);
    engine.nkeys = 3;
    for (int c = 0; c < 8; c++) for (int b = 0; b < 16; b++) engine.secrets[c][b] = (uint8_t)(0xA0 + c + b);
    W = this;
  }
  static void sent(const AppSend& s) {
    W->sent_calls++;
    uint8_t conv[CONV_ID_LEN] = {};
    if (!s.dm) {   // convOfChannel
      conv[0] = CONV_CHANNEL;
      memcpy(&conv[1], W->engine.secrets[s.channel], CONV_ID_LEN - 1);
    }
    logAppSend(W->st, s, conv, W->engine.node_name, W->now, clock_ms);
  }
  // the app sends a command; the engine reads and handles it in its next loop
  void command(const uint8_t* f, size_t len) {
    app.send(f, len);
    engine.loop();
  }
  size_t dm(uint8_t type, uint8_t attempt, uint32_t ts, int to, const char* text, size_t text_len = (size_t)-1) {
    uint8_t f[APP_FRAME_MAX];
    if (text_len == (size_t)-1) text_len = strlen(text);
    f[0] = 2;
    f[1] = type;
    f[2] = attempt;
    memcpy(&f[3], &ts, 4);
    memcpy(&f[7], engine.keys[to], 6);
    memcpy(&f[13], text, text_len);
    command(f, 13 + text_len);
    return 13 + text_len;
  }
  void chan(uint8_t type, uint8_t idx, uint32_t ts, const char* text, size_t text_len = (size_t)-1) {
    uint8_t f[APP_FRAME_MAX];
    if (text_len == (size_t)-1) text_len = strlen(text);
    f[0] = 3;
    f[1] = type;
    f[2] = idx;
    memcpy(&f[3], &ts, 4);
    memcpy(&f[7], text, text_len);
    command(f, 7 + text_len);
  }
  uint32_t lastAck() const {   // the expected ACK in the engine's last reply (RESP_CODE_SENT)
    uint32_t a;
    memcpy(&a, &app.last().buf[2], 4);
    return a;
  }
};

static int countOut(uint8_t out) {
  int n = 0;
  for (int i = 0; i < msg_count; i++) n += msgs[i].out == out;
  return n;
}

// An app message must never be ST_SENDING: ChatClient::checkDMRetries sends every ST_SENDING record again
// (chat_client.cpp:361 at v0.5.0: `if (m->status != ST_SENDING || ...) continue;`).
static bool noAppRetries() {
  for (int i = 0; i < msg_count; i++) {
    if (msgs[i].out == OUT_APP && (msgs[i].status == ST_SENDING || msgs[i].deadline != 0)) return false;
  }
  return true;
}

static int appRecords() { return countOut(OUT_APP); }

static void testDmLogged() {
  World* w = new World();
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 1, "hello from the app");
  CHECK(w->engine.ntx == 1);
  CHECK(w->app.out_n == 1 && w->app.last().buf[0] == APP_RESP_SENT);
  CHECK(msg_count == 1);
  Msg& m = msgs[0];
  uint8_t conv[CONV_ID_LEN];
  contactConv(conv, 1);
  CHECK(memcmp(m.conv, conv, CONV_ID_LEN) == 0);
  CHECK(m.out == OUT_APP);
  CHECK(m.status == ST_SENT);
  CHECK(m.sender_ts == 1800000000);   // the app's, as on air
  CHECK(m.ts == w->now);              // ours, for display
  CHECK(strcmp(m.text, "hello from the app") == 0);
  CHECK(m.ack == w->lastAck() && m.ack == fakeAck(1800000000, 0, "hello from the app"));
  CHECK(m.attempt == 0 && m.unread == 0 && m.deadline == 0);
  CHECK(msg_added == 1);
  CHECK(saves_requested > 0);
  // its ACK marks it
  CHECK(ackRecv(w->st, m.ack, clock_ms));
  CHECK(m.status == ST_ACKED);
  delete w;
}

static void testDmRejected() {
  World* w = new World();
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 3, "to someone unknown");   // key 3 is not a contact: ERR_CODE_NOT_FOUND
  CHECK(w->app.last().buf[0] == 1 && w->app.last().buf[1] == 2);
  w->dm(1, 0, 1800000001, 1, "clock");          // TXT_TYPE_CLI_DATA: sent, with no ACK
  CHECK(w->app.last().buf[0] == APP_RESP_SENT);
  w->dm(3, 0, 1800000002, 1, "status");         // TXT_TYPE_CLI_COMMAND: sent too
  CHECK(w->app.last().buf[0] == APP_RESP_SENT);
  w->dm(2, 0, 1800000003, 1, "signed");         // TXT_TYPE_SIGNED_PLAIN: unsupported
  CHECK(w->app.last().buf[0] == 1);
  char longtext[APP_FRAME_MAX];
  memset(longtext, 'x', sizeof(longtext));
  w->dm(APP_TXT_PLAIN, 0, 1800000004, 1, longtext, 161);   // 161 bytes: too long, ERR_CODE_TABLE_FULL
  CHECK(w->app.last().buf[0] == 1 && w->app.last().buf[1] == 3);
  w->dm(APP_TXT_PLAIN, 4, 1800000005, 1, longtext, 159);   // attempt 4 hides its number at the end: 158 at most
  CHECK(w->app.last().buf[0] == 1);
  w->chan(APP_TXT_PLAIN, 9, 1800000006, "no such channel");
  CHECK(w->app.last().buf[0] == 1);
  w->chan(1, 0, 1800000007, "not plain");
  CHECK(w->app.last().buf[0] == 1);
  CHECK(msg_count == 0);   // CLI messages went on air but are not chat: never logged
  CHECK(w->engine.ntx == 2);
  CHECK(w->st.acks[0].ack == 0);
  // the frame with the most text a command can carry and no NUL in it: nothing read past it
  w->dm(APP_TXT_PLAIN, 0, 1800000008, 1, longtext, APP_FRAME_MAX - 13);
  CHECK(msg_count == 0);
  delete w;
}

static void testReplyNotDelivered() {
  World* w = new World();
  // Bluetooth refuses the reply (disconnected, or its send queue full): the engine has queued the message all the same
  w->app.accept_writes = false;
  w->app.connected = false;
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "reply lost");
  w->chan(APP_TXT_PLAIN, 1, 1800000001, "reply lost too");
  CHECK(w->engine.ntx == 2);
  CHECK(msg_count == 2 && appRecords() == 2);
  // and the engine is told what the link said
  uint8_t ok[1] = { 0 };
  CHECK(w->tap.writeFrame(ok, 1) == 0);
  w->app.accept_writes = true;
  CHECK(w->tap.writeFrame(ok, 1) == 1);
  CHECK(msg_count == 2);   // those OKs answered no command
  delete w;
}

// Everything the engine writes reaches the app unchanged and in order, and every command reaches the engine
// unchanged: run the same script with and without the tap.
static void script(World* w) {
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "one");
  uint8_t get_time[1] = { 5 };
  w->command(get_time, 1);
  w->chan(APP_TXT_PLAIN, 2, 1800000001, "two");
  uint8_t sync[1] = { 10 };
  w->command(sync, 1);
  w->dm(APP_TXT_PLAIN, 1, 1800000000, 0, "one");
  w->dm(APP_TXT_PLAIN, 0, 1800000002, 3, "nobody");
  w->engine.loop();   // nothing to read
}

static void testPassThrough() {
  World* tapped = new World();
  script(tapped);
  World* direct = new World();
  direct->engine.serial = &direct->app;   // the engine on the app's link itself, as at v0.5.0
  script(direct);
  CHECK(tapped->app.out_n == direct->app.out_n && tapped->app.out_n == 6);
  for (int i = 0; i < tapped->app.out_n && i < direct->app.out_n; i++) {
    CHECK(tapped->app.out[i].len == direct->app.out[i].len);
    CHECK(memcmp(tapped->app.out[i].buf, direct->app.out[i].buf, tapped->app.out[i].len) == 0);
  }
  CHECK(tapped->engine.ntx == direct->engine.ntx);
  for (int i = 0; i < tapped->engine.ntx; i++) CHECK(strcmp(tapped->engine.tx[i].text, direct->engine.tx[i].text) == 0);
  delete direct;
  delete tapped;

  World* w = new World();   // the other calls go straight through
  CHECK(w->app.enabled && w->tap.isEnabled());
  w->tap.disable();
  CHECK(!w->app.enabled && !w->tap.isEnabled());
  w->tap.enable();
  w->app.connected = false;
  CHECK(!w->tap.isConnected());
  w->app.busy = true;
  CHECK(w->tap.isWriteBusy());
  w->tap.loop();
  CHECK(w->app.loops == 1);
  delete w;
}

// Another wrapper on the link that answers some commands itself (as a gate refusing sends while the radio is off
// would: ERR on the link, the command never reaches the engine). The tap works over any link; outside such a gate it
// sees no command, inside it it sees the command and then the refusal: nothing is logged either way.
class Gate : public Link {
public:
  Link& in;
  bool refuse = true;
  explicit Gate(Link& link) : in(link) { }
  void enable() override { in.enable(); }
  void disable() override { in.disable(); }
  bool isEnabled() const override { return in.isEnabled(); }
  bool isConnected() const override { return in.isConnected(); }
  void loop() override { in.loop(); }
  bool isWriteBusy() const override { return in.isWriteBusy(); }
  size_t writeFrame(const uint8_t src[], size_t len) override { return in.writeFrame(src, len); }
  size_t checkRecvFrame(uint8_t dest[]) override {
    size_t len = in.checkRecvFrame(dest);
    if (len == 0 || !refuse || (dest[0] != 2 && dest[0] != 3)) return len;
    static const uint8_t bad_state[2] = { 1, 4 };   // RESP_CODE_ERR, ERR_CODE_BAD_STATE
    in.writeFrame(bad_state, 2);
    return 0;
  }
};

static void testComposed() {
  World* w = new World();
  Gate gate(w->app);   // gate inside, tap outside
  AppSendTap<Link> outer(gate, World::sent);
  w->engine.serial = &outer;
  outer.enable();
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "refused");
  w->chan(APP_TXT_PLAIN, 0, 1800000001, "refused too");
  CHECK(w->engine.ntx == 0 && msg_count == 0 && w->app.out_n == 2 && w->app.last().buf[0] == 1);
  gate.refuse = false;
  w->dm(APP_TXT_PLAIN, 0, 1800000002, 0, "let through");
  CHECK(w->engine.ntx == 1 && msg_count == 1 && msgs[0].out == OUT_APP);
  AppSendTap<Link> inner(w->app, World::sent);   // tap inside, gate outside
  Gate gate2(inner);
  w->engine.serial = &gate2;
  w->dm(APP_TXT_PLAIN, 0, 1800000003, 0, "refused");
  w->chan(APP_TXT_PLAIN, 0, 1800000004, "refused too");
  w->engine.loop();
  uint8_t ok[1] = { 0 };
  inner.writeFrame(ok, 1);   // a later OK is no reply to them
  CHECK(w->engine.ntx == 1 && msg_count == 1);
  gate2.refuse = false;
  w->chan(APP_TXT_PLAIN, 0, 1800000005, "let through");
  CHECK(w->engine.ntx == 2 && msg_count == 2);
  delete w;
}

static void testOnlyItsReply() {
  World* w = new World();
  uint8_t set_channel[2] = { 32, 0 };
  w->command(set_channel, 2);   // replied OK, like a channel message: but not one
  uint8_t get_time[1] = { 5 };
  w->command(get_time, 1);
  CHECK(msg_count == 0);

  // a send command the engine leaves without a reply: the next read ends it, so a later OK logs nothing
  w->engine.replies = false;
  w->chan(APP_TXT_PLAIN, 0, 1800000000, "never answered");
  w->engine.replies = true;
  w->engine.loop();   // reads nothing
  uint8_t ok[1] = { 0 };
  w->tap.writeFrame(ok, 1);
  CHECK(msg_count == 0);

  // something else written before the reply: only the first write after a command is its reply (nothing logged)
  uint8_t cmd[20] = { 3, 0, 0 };
  uint32_t ts = 1800000001;
  memcpy(&cmd[3], &ts, 4);
  memcpy(&cmd[7], "early", 5);
  w->app.send(cmd, 12);
  CHECK(w->tap.checkRecvFrame(w->engine.cmd_frame) == 12);
  uint8_t confirmed[9] = { 0x82 };   // PUSH_CODE_SEND_CONFIRMED
  w->tap.writeFrame(confirmed, 9);
  w->tap.writeFrame(ok, 1);
  CHECK(msg_count == 0);

  // one reply logs once: a second OK is not a second message
  w->chan(APP_TXT_PLAIN, 0, 1800000002, "once");
  CHECK(msg_count == 1);
  w->tap.writeFrame(ok, 1);
  CHECK(msg_count == 1);
  CHECK(w->sent_calls == 1);
  delete w;
}

// Frames straight to the tap, each followed by the reply that would accept a well-formed send
// (each frame copied into memory of exactly its length, so reading past it is an error the sanitizer reports)
static bool accepted(const uint8_t* f, size_t len, const uint8_t* reply, size_t reply_len) {
  AppCmd c;
  memset(&c, 0xEE, sizeof(c));
  uint8_t* frame = new uint8_t[len ? len : 1];
  memcpy(frame, f, len);
  appCommand(c, len ? frame : frame + 1, len);
  delete[] frame;
  uint8_t* r = new uint8_t[reply_len ? reply_len : 1];
  memcpy(r, reply, reply_len);
  AppSend s;
  bool ok = appReply(c, reply_len ? r : r + 1, reply_len, s);
  delete[] r;
  return ok;
}

static void testMalformedFrames() {
  static const uint8_t sent[10] = { 6, 1, 1, 2, 3, 4, 0, 0, 0, 0 }, ok[1] = { 0 };
  uint8_t f[APP_FRAME_MAX + 16];
  memset(f, 'a', sizeof(f));
  f[0] = 2;
  f[1] = 0;
  for (size_t len = 0; len <= 13; len++) CHECK(!accepted(f, len, sent, 10));   // the engine needs one text byte
  CHECK(accepted(f, 14, sent, 10));
  CHECK(!accepted(f, 14, sent, 9));
  static const uint8_t sent11[11] = { 6, 1, 1, 2, 3, 4, 0, 0, 0, 0, 0 };
  CHECK(!accepted(f, 14, sent11, 11));
  CHECK(!accepted(f, 14, ok, 1));
  static const uint8_t other10[10] = { 0x88, 1, 1, 2, 3, 4, 0, 0, 0, 0 };   // as long as RESP_CODE_SENT, not it
  CHECK(!accepted(f, 14, other10, 10));
  CHECK(!accepted(f, APP_FRAME_MAX + 1, sent, 10));   // longer than any frame: not taken
  f[0] = 3;
  for (size_t len = 0; len <= 6; len++) CHECK(!accepted(f, len, ok, 1));   // no timestamp: never logged
  CHECK(accepted(f, 7, ok, 1));   // a header and no text: "<name>: " went on air
  CHECK(!accepted(f, 7, ok, 0));
  CHECK(!accepted(f, 7, sent, 10));
  static const uint8_t disabled[1] = { 15 };   // RESP_CODE_DISABLED: one byte, not OK
  CHECK(!accepted(f, 7, disabled, 1));
  CHECK(!accepted(f, APP_FRAME_MAX + 1, ok, 1));   // longer than any frame: not taken
  uint8_t ok2[2] = { 0, 0 };
  CHECK(!accepted(f, 7, ok2, 2));
  for (uint8_t type = 1; type < 4; type++) {
    f[1] = type;
    CHECK(!accepted(f, 20, ok, 1));
    f[0] = 2;
    CHECK(!accepted(f, 20, sent, 10));
    f[0] = 3;
  }
  f[1] = 0;
  for (int code = 0; code < 256; code++) {   // no other command waits for a reply
    if (code == 2 || code == 3) continue;
    f[0] = (uint8_t)code;
    CHECK(!accepted(f, 20, ok, 1) && !accepted(f, 20, sent, 10));
  }
  // nothing waits before any command was read, and a reply of length 0 is read as nothing
  AppCmd c = {};
  AppSend s;
  CHECK(!appReply(c, ok, 1, s));
  f[0] = 3;
  appCommand(c, f, 10);
  CHECK(!appReply(c, NULL, 0, s));
  CHECK(!appReply(c, ok, 1, s));   // and that ended it
  // more DM text than a record holds, "accepted": the engine refuses it, and if it didn't, nothing is cut and logged
  f[0] = 2;
  memset(&f[13], 'm', 161);
  CHECK(!accepted(f, 13 + 161, sent, 10));
  CHECK(accepted(f, 13 + 160, sent, 10));
  SentState st = {};
  msg_count = 0;
  s.dm = true;
  s.text = &f[13];
  s.text_len = 161;
  CHECK(logAppSend(st, s, NULL, "Tester", 1, clock_ms) == NULL && msg_count == 0);
}

static void testChannelText() {
  // what is logged is what went on air: every text length around the cut, and every name length
  for (int name_len = 0; name_len <= 31; name_len += name_len ? 5 : 1) {
    for (int text_len = 0; text_len <= 169; text_len++) {
      World* w = new World();
      memset(w->engine.node_name, 'N', name_len);
      w->engine.node_name[name_len] = 0;
      uint8_t f[APP_FRAME_MAX + 8];
      uint32_t ts = 1800000000 + text_len;
      f[0] = 3;
      f[1] = 0;
      f[2] = 4;
      memcpy(&f[3], &ts, 4);
      for (int i = 0; i < text_len; i++) f[7 + i] = (uint8_t)('a' + i % 26);
      f[7 + text_len] = 'Z';   // not part of the frame: the text has no NUL
      w->command(f, 7 + text_len);
      CHECK(msg_count == 1 && w->engine.ntx == 1);
      if (msg_count == 1 && w->engine.ntx == 1) {
        CHECK(strcmp(msgs[0].text, w->engine.tx[0].text) == 0);
        CHECK(strlen(msgs[0].text) == (size_t)(name_len + 2 + text_len < 160 ? name_len + 2 + text_len : 160));
        CHECK(msgs[0].conv[0] == CONV_CHANNEL && memcmp(&msgs[0].conv[1], w->engine.secrets[4], 6) == 0);
        CHECK(msgs[0].sender_ts == ts && msgs[0].attempt == 0 && msgs[0].status == ST_SENT);
      }
      delete w;
    }
  }
  World* w = new World();
  // UTF-8 kept byte for byte; cut inside a character exactly where the engine cuts it
  const char* utf8 = "gr\xC3\xBC\xC3\x9F" "e \xE2\x9C\x93";
  w->chan(APP_TXT_PLAIN, 0, 1800000000, utf8);
  CHECK(strcmp(msgs[0].text, "Tester: gr\xC3\xBC\xC3\x9F" "e \xE2\x9C\x93") == 0);
  char many[170];
  for (int i = 0; i < 168; i += 2) memcpy(&many[i], "\xC3\xA9", 2);
  w->chan(APP_TXT_PLAIN, 0, 1800000001, many, 168);   // 8 + 152 bytes: the cut leaves whole characters
  CHECK(strcmp(msgs[1].text, w->engine.tx[1].text) == 0 && strlen(msgs[1].text) == 160);
  w->chan(APP_TXT_PLAIN, 0, 1800000002, many + 1, 167);   // shifted by one: the cut splits a character
  CHECK(strcmp(msgs[2].text, w->engine.tx[2].text) == 0 && (uint8_t)msgs[2].text[159] == 0xC3);
  // a NUL inside the text ends it for every receiver, and in the log
  w->chan(APP_TXT_PLAIN, 0, 1800000003, "before\0after", 12);
  CHECK(strcmp(msgs[3].text, "Tester: before") == 0 && strcmp(w->engine.tx[3].text, "Tester: before") == 0);
  CHECK(msgs[3].text[14] == 0 && msgs[3].text[15] == 0);   // nothing after it is kept
  // a node name longer than any (NodePrefs holds 31 bytes): the record still holds no more than MAX_TEXT_LEN
  char name[200];
  memset(name, 'N', sizeof(name) - 1);
  name[sizeof(name) - 1] = 0;
  AppSend s = {};
  s.text = (const uint8_t*)"text";
  s.text_len = 4;
  uint8_t conv[CONV_ID_LEN];
  channelConv(conv, 0);
  Msg* m = logAppSend(w->st, s, conv, name, 1, clock_ms);
  CHECK(m && strlen(m->text) == 160 && m->text[157] == 'N' && m->text[158] == ':');
  delete w;
}

static void testDmText() {
  World* w = new World();
  char text[161];
  memset(text, 'q', 160);
  text[160] = 0;
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, text, 160);   // the longest: 160 bytes, no NUL in the frame
  CHECK(msg_count == 1 && strcmp(msgs[0].text, text) == 0);
  w->dm(APP_TXT_PLAIN, 0, 1800000001, 0, "first\0hidden", 12);   // the engine sends up to the NUL
  CHECK(msg_count == 2 && strcmp(msgs[1].text, "first") == 0 && strcmp(w->engine.tx[1].text, "first") == 0);
  CHECK(msgs[1].ack == fakeAck(1800000001, 0, "first"));
  w->dm(APP_TXT_PLAIN, 0, 1800000002, 0, "\xF0\x9F\x93\xA1 caf\xC3\xA9");
  CHECK(strcmp(msgs[2].text, "\xF0\x9F\x93\xA1 caf\xC3\xA9") == 0);
  // a short one after a long one: the end of the frame is where its length says, whatever follows it in memory
  w->dm(APP_TXT_PLAIN, 0, 1800000003, 0, "hi");
  CHECK(strcmp(msgs[3].text, "hi") == 0);
  w->chan(APP_TXT_PLAIN, 0, 1800000004, text, 150);
  w->chan(APP_TXT_PLAIN, 0, 1800000005, "yo");
  CHECK(strcmp(msgs[5].text, "Tester: yo") == 0 && strcmp(w->engine.tx[5].text, "Tester: yo") == 0);
  w->dm(APP_TXT_PLAIN, 0, 1800000009, 0, text, 161);   // the longest text and a NUL as the frame's last byte
  CHECK(w->engine.ntx == 7 && msg_count == 7 && strcmp(msgs[6].text, text) == 0);
  delete w;
}

static void testDmRetries() {
  World* w = new World();
  // the app's retries: the same timestamp and text, the attempt counting up (meshcore_py does this; the official
  // app is closed source). Attempts 0-7: 4 direct + 4 flood in the app's settings since 1.51.0
  uint32_t acks[8];
  for (int a = 0; a < 8; a++) {
    w->dm(APP_TXT_PLAIN, (uint8_t)a, 1800000000, 1, "are you there?");
    acks[a] = w->lastAck();
  }
  CHECK(w->engine.ntx == 8);   // eight commands, eight packets queued by the engine (none by the tap)...
  CHECK(msg_count == 1);         // ...one message, so one record
  CHECK(msgs[0].attempt == 7 && msgs[0].ack == acks[7] && msgs[0].status == ST_SENT);
  CHECK(acks[4] == acks[0] && acks[1] != acks[0]);   // MeshCore's ACK covers attempt & 3
  int entries = 0;
  for (int i = 0; i < MAX_SENT_ACKS; i++) entries += w->st.acks[i].ack != 0;
  CHECK(entries == 4);   // one per distinct ACK
  // a late ACK of the first attempt
  CHECK(ackRecv(w->st, acks[0], clock_ms));
  CHECK(msgs[0].status == ST_ACKED);
  // the app didn't hear it (it never learns ACKs it missed) and sends again: still ACKed
  w->dm(APP_TXT_PLAIN, 2, 1800000000, 1, "are you there?");
  CHECK(msg_count == 1 && msgs[0].status == ST_ACKED && msgs[0].attempt == 2);
  // the same ACK twice, and an ACK of another attempt: nothing changes
  int seq = (int)msg_seq;
  CHECK(!ackRecv(w->st, acks[0], clock_ms));
  CHECK(ackRecv(w->st, acks[1], clock_ms));
  CHECK(msgs[0].status == ST_ACKED && (int)msg_seq == seq);
  CHECK(noAppRetries());
  delete w;
}

static void testNewSendOrRetry() {
  World* w = new World();
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "ok");
  uint32_t a0 = w->lastAck();
  w->dm(APP_TXT_PLAIN, 0, 1800000060, 0, "ok");   // the same text a minute later: another message
  uint32_t a1 = w->lastAck();
  w->dm(APP_TXT_PLAIN, 0, 1800000060, 0, "on my way");   // another text in the same second: another message
  uint32_t a2 = w->lastAck();
  w->dm(APP_TXT_PLAIN, 0, 1800000060, 1, "ok");   // the same message, to another contact
  uint32_t a3 = w->lastAck();
  CHECK(msg_count == 4);
  CHECK(ackRecv(w->st, a2, clock_ms));
  CHECK(msgs[2].status == ST_ACKED);
  CHECK(msgs[0].status == ST_SENT && msgs[1].status == ST_SENT && msgs[3].status == ST_SENT);
  CHECK(ackRecv(w->st, a0, clock_ms));
  CHECK(msgs[0].status == ST_ACKED && msgs[1].status == ST_SENT && msgs[3].status == ST_SENT);
  // The ACK doesn't depend on the recipient, and doesn't say who sent it: the same text to two contacts in one
  // second expects one ACK value from both. Whichever of them sent it, it marks neither, and later copies nothing.
  CHECK(a3 == a1);
  CHECK(ackRecv(w->st, a1, clock_ms));
  CHECK(msgs[1].status == ST_SENT && msgs[3].status == ST_SENT);
  CHECK(!ackRecv(w->st, a3, clock_ms));
  CHECK(msgs[1].status == ST_SENT && msgs[3].status == ST_SENT);
  w->dm(APP_TXT_PLAIN, 1, 1800000060, 1, "ok");   // a retry to one of them: its own ACK, for that contact only
  CHECK(ackRecv(w->st, w->lastAck(), clock_ms));
  CHECK(msgs[3].status == ST_ACKED && msgs[1].status == ST_SENT);
  CHECK(!ackRecv(w->st, 0x12345678, clock_ms));   // not ours
  CHECK(!ackRecv(w->st, 0, clock_ms));
  delete w;
}

static void testKeyboardAndAppSameSecond() {
  World* w = new World();
  keyboardDM(w->st, 0, 1800000000, "typed here");
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "sent from the phone");   // the same contact and second
  uint32_t app_ack = w->lastAck();
  CHECK(msg_count == 2 && msgs[0].out == OUT_DEVICE && msgs[1].out == OUT_APP);
  CHECK(ackRecv(w->st, msgs[0].ack, clock_ms));   // the keyboard one's ACK: before, the newest record of that second got it
  CHECK(msgs[0].status == ST_ACKED && msgs[1].status == ST_SENT);
  CHECK(ackRecv(w->st, app_ack, clock_ms));
  CHECK(msgs[1].status == ST_ACKED);
  // the same text typed and sent from the app in one second: the same packet, queued twice; the recipient's ACK
  // value is the same for both, so it marks both
  keyboardDM(w->st, 0, 1800000010, "same");
  w->dm(APP_TXT_PLAIN, 0, 1800000010, 0, "same");
  CHECK(msg_count == 4 && msgs[3].out == OUT_APP);   // the app's is not merged into the keyboard's record
  CHECK(w->lastAck() == msgs[2].ack);
  CHECK(ackRecv(w->st, msgs[2].ack, clock_ms));
  CHECK(msgs[2].status == ST_ACKED && msgs[3].status == ST_ACKED);
  delete w;
}

static void testAppAckTableFull() {
  World* w = new World();
  uint32_t first = 0;
  for (int i = 0; i <= MAX_SENT_ACKS; i++) {
    char t[16];
    snprintf(t, sizeof(t), "msg %d", i);
    w->dm(APP_TXT_PLAIN, 0, 1800000000 + i, 2, t);
    if (i == 0) first = w->lastAck();
  }
  CHECK(msg_count == MAX_SENT_ACKS + 1);
  CHECK(!ackRecv(w->st, first, clock_ms));   // its entry was overwritten: the message stays sent, not ACKed
  for (int i = 0; i < msg_count; i++) CHECK(msgs[i].status == ST_SENT);
  CHECK(ackRecv(w->st, msgs[msg_count - 1].ack, clock_ms));
  CHECK(msgs[msg_count - 1].status == ST_ACKED && msgs[0].status == ST_SENT);
  delete w;
}

// An app DM's entry expires like a typed one's: a late ACK no longer marks it.
static void testAppAckExpires() {
  World* w = new World();
  clock_ms = 5000000;   // an hour and a half after boot
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "app, in time");
  uint32_t in_time = w->lastAck();
  w->dm(APP_TXT_PLAIN, 0, 1800000001, 0, "app, then late");
  uint32_t late = w->lastAck();
  clock_ms += ACK_LIFETIME_MS - 1;
  CHECK(ackRecv(w->st, in_time, clock_ms) && msgs[0].status == ST_ACKED);
  clock_ms += 1;
  CHECK(!ackRecv(w->st, late, clock_ms) && msgs[1].status == ST_SENT);
  delete w;
}

// An app DM's entry follows the engine's own timeout for its attempt, which the engine's reply carries
// (RESP_CODE_SENT bytes 6-9), as a typed DM's does.
static void testAppDmLifetime() {
  World* w = new World();
  w->engine.est_timeout = DIRECT_7_HOPS_SF12_MS;
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "app, far away");
  uint32_t in_time = w->lastAck();
  w->dm(APP_TXT_PLAIN, 0, 1800000001, 1, "app, too late");
  uint32_t late = w->lastAck();
  idle(ACK_LIFETIME_MS);   // past the floor: the app still waits
  CHECK(ackRecv(w->st, in_time, clock_ms) && msgs[0].status == ST_ACKED);
  idle(2 * DIRECT_7_HOPS_SF12_MS - ACK_LIFETIME_MS);
  CHECK(!ackRecv(w->st, late, clock_ms) && msgs[1].status == ST_SENT);
  delete w;
  // the timeout as the tap reads it, little-endian
  AppCmd c = {};
  AppSend s;
  const uint8_t cmd[14] = { APP_CMD_SEND_DM, APP_TXT_PLAIN, 0, 1, 2, 3, 4, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 'x' };
  const uint8_t reply[APP_SENT_LEN] = { APP_RESP_SENT, 0, 1, 2, 3, 4, 0x78, 0x56, 0x34, 0x12 };
  appCommand(c, cmd, sizeof(cmd));
  CHECK(appReply(c, reply, sizeof(reply), s) && s.timeout == 0x12345678u);
}

static void testAppEvicted() {
  World* w = new World();
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "old one");
  uint32_t ack = w->lastAck();
  for (int i = 0; i < MSG_LOG_SIZE; i++) {   // replies fill the log, its conversation the busiest: it is pushed out
    Msg* r = msgAdd();
    contactConv(r->conv, 0);
    r->ts = r->sender_ts = 1800000100 + i;
    snprintf(r->text, sizeof(r->text), "reply %d", i);
  }
  CHECK(msg_count == MSG_LOG_SIZE && countOut(OUT_APP) == 0);
  CHECK(ackRecv(w->st, ack, clock_ms));   // expected, but its message is gone: nothing is marked
  for (int i = 0; i < msg_count; i++) CHECK(msgs[i].status == ST_RECV);
  w->dm(APP_TXT_PLAIN, 1, 1800000000, 0, "old one");   // a retry of it comes back as a new record
  CHECK(msgs[msg_count - 1].out == OUT_APP && strcmp(msgs[msg_count - 1].text, "old one") == 0);
  CHECK(msgs[msg_count - 1].attempt == 1 && msgs[msg_count - 1].ack == w->lastAck());
  delete w;
}

// After an ambiguous ACK the app's attempt 4 expects attempt 0's value again (MeshCore's ACK covers attempt & 3): it
// renews its remembered entry, which stays ambiguous, so a later copy of the other contact's ACK can't mark it.
// Before, the entries were dropped, attempt 4 made a new one, and the copy marked the wrong DM [ok].
static void testAmbiguousNotRevivedByAttempt4() {
  World* w = new World();
  w->dm(APP_TXT_PLAIN, 0, 1800001200, 0, "same to both");   // to A
  uint32_t v0 = w->lastAck();
  w->dm(APP_TXT_PLAIN, 0, 1800001200, 1, "same to both");   // to B, the same second
  CHECK(w->lastAck() == v0);
  CHECK(ackRecv(w->st, v0, clock_ms));   // B's ACK: whose it is can't be told
  CHECK(msgs[0].status == ST_SENT && msgs[1].status == ST_SENT);
  for (uint8_t a = 1; a <= 4; a++) {   // the app retries A, which never heard its ACK
    idle(15000);
    w->dm(APP_TXT_PLAIN, a, 1800001200, 0, "same to both");
  }
  CHECK(w->lastAck() == v0);
  idle(1000);
  CHECK(ackRecv(w->st, v0, clock_ms));   // a later copy of B's ACK (or A's own: still can't be told)
  CHECK(msgs[0].status == ST_SENT && msgs[1].status == ST_SENT);
  CHECK(!ackRecv(w->st, v0, clock_ms));
  w->dm(APP_TXT_PLAIN, 5, 1800001200, 0, "same to both");   // attempt 5: attempt 1's value, A's alone
  CHECK(ackRecv(w->st, w->lastAck(), clock_ms));
  CHECK(msgs[0].status == ST_ACKED && msgs[1].status == ST_SENT);
  delete w;
}

// The same under table pressure: many other DM attempts (more than the table holds) don't make the table forget the
// ambiguous value, so the app's attempt 4, or a typed DM's retry expecting the value, is still ambiguous, and a late
// copy of the first ACK marks nothing. Before, heard entries made room first: after about 13 other attempts the value
// was forgotten, and the copy marked the wrong DM [ok], stopping a typed one's retries.
static void testAmbiguousOutlivesPressure() {
  for (int variant = 0; variant < 3; variant++) {   // B not retried, B retried too, the other DMs answered
    World* w = new World();
    w->dm(APP_TXT_PLAIN, 0, 1800001200, 0, "same to both");   // to A
    uint32_t v0 = w->lastAck();
    w->dm(APP_TXT_PLAIN, 0, 1800001200, 1, "same to both");   // to B, the same second
    CHECK(ackRecv(w->st, v0, clock_ms));   // B's ACK: whose it is can't be told
    for (int i = 0; i < 2 * MAX_SENT_ACKS; i++) {
      idle(500);
      char t[16];
      snprintf(t, sizeof(t), "other %d", i);
      w->dm(APP_TXT_PLAIN, 0, 1800001300 + i, 2, t);
      if (variant == 2) CHECK(ackRecv(w->st, w->lastAck(), clock_ms));
    }
    for (uint8_t a = 1; a <= 4; a++) {
      idle(15000);
      w->dm(APP_TXT_PLAIN, a, 1800001200, 0, "same to both");
      if (variant == 1 && a < 4) w->dm(APP_TXT_PLAIN, a, 1800001200, 1, "same to both");
    }
    CHECK(w->lastAck() == v0);
    idle(1000);
    CHECK(ackRecv(w->st, v0, clock_ms));   // a late copy of B's ACK
    CHECK(msgs[0].status == ST_SENT && msgs[1].status == ST_SENT);
    delete w;
  }
  // a DM typed here to C with the same text in that second: its retry expects the value the app's two left ambiguous
  World* w = new World();
  w->dm(APP_TXT_PLAIN, 0, 1800001200, 0, "same to all");
  w->dm(APP_TXT_PLAIN, 0, 1800001200, 1, "same to all");
  Msg* c = keyboardDM(w->st, 2, 1800001200, "same to all");
  idle(2000);
  w->dm(APP_TXT_PLAIN, 1, 1800001200, 0, "same to all");   // the app retries both quickly
  w->dm(APP_TXT_PLAIN, 1, 1800001200, 1, "same to all");
  uint32_t v1 = w->lastAck();
  CHECK(ackRecv(w->st, v1, clock_ms));   // A's or B's: ambiguous
  for (int i = 0; i < 2 * MAX_SENT_ACKS; i++) {
    idle(500);
    char t[16];
    snprintf(t, sizeof(t), "other %d", i);
    w->dm(APP_TXT_PLAIN, 0, 1800001300 + i, 2, t);
  }
  idle(10000);
  retry(w->st, c);   // C's attempt 0 timed out
  CHECK(c->ack == v1);
  idle(1000);
  CHECK(ackRecv(w->st, v1, clock_ms));   // a late copy of A's or B's ACK
  CHECK(c->status == ST_SENDING);   // still retried
  delete w;
}

// After a reboot the app can send again a message this device logged before it (the same timestamp and text): its
// record, loaded from flash, is updated and expects the ACK again, so the ACK marks it, and its repeats count on it.
// No other loaded record is marked or counted: not one typed here of the same message, nor one whose direction is
// unknown, though newer.
static void testLoadedAppRecordSentAgain() {
  const uint32_t T = 1800000500;
  for (int k = 0; k < 3; k++) {
    World* w = new World();
    Msg* app = loaded(0, OUT_APP, ST_SENT, T, "again");
    app->attempt = 1;
    Msg* typed = loaded(0, OUT_DEVICE, ST_FAILED, T, "again");
    Msg* odd = loaded(0, UNKNOWN_OUT[k], ST_FAILED, T, "again");
    w->dm(APP_TXT_PLAIN, 2, T, 0, "again");   // the app's next attempt, after the reboot
    CHECK(msg_count == 3 && app->attempt == 2 && app->ack == w->lastAck());
    CHECK(ackRecv(w->st, w->lastAck(), clock_ms));
    CHECK(app->status == ST_ACKED && typed->status == ST_FAILED && odd->status == ST_FAILED);
    delete w;

    w = new World();
    Msg* chan = loadedChan(0, OUT_APP, ST_SENT, T, "Tester: again");
    chan->attempt = 3;
    Msg* chan_typed = loadedChan(0, OUT_DEVICE, ST_SENT, T, "Tester: again");
    chan_typed->attempt = 7;
    Msg* chan_odd = loadedChan(0, UNKNOWN_OUT[k], ST_FAILED, T, "Tester: again");
    chan_odd->attempt = 5;
    keyboardChan(w->st, 0, T + 9, "something else");   // first a typed one of ours, which went out
    echoIdle(w->st);
    w->chan(APP_TXT_PLAIN, 0, T, "again");
    CHECK(msg_count == 4 && w->st.echo == ECHO_WAIT_TX);
    uint8_t h[ECHO_HASH_LEN];
    memset(h, 0x77, sizeof(h));
    echoTx(w->st, h);
    echoRx(w->st, h);
    CHECK(chan->attempt == 4 && chan_typed->attempt == 7 && chan_odd->attempt == 5);
    delete w;
  }
}

static void testPrefixTwins() {
  World* w = new World();
  // two contacts with the same 6-byte key prefix: the engine sends to the first, and the log's conversation is that
  // prefix, which is how the device finds a DM thread's contact too (contactByConv)
  memcpy(w->engine.keys[3], w->engine.keys[1], 6);
  w->engine.nkeys = 4;
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 3, "prefix twin");
  CHECK(w->engine.tx[0].to == 1);
  CHECK(memcmp(&msgs[0].conv[1], w->engine.keys[1], 6) == 0);
  delete w;
}

static void testAppEchoes() {
  World* w = new World();
  uint8_t h1[ECHO_HASH_LEN] = { 1, 2, 3, 4, 5, 6, 7, 8 }, h2[ECHO_HASH_LEN] = { 9, 9, 9, 9, 9, 9, 9, 9 };
  // a keyboard channel message, then the app's in the same second with other text
  Msg* k = msgAdd();
  k->conv[0] = CONV_CHANNEL;
  memcpy(&k->conv[1], w->engine.secrets[0], 6);
  k->ts = k->sender_ts = 1800000000;
  k->out = OUT_DEVICE;
  k->status = ST_SENT;
  snprintf(k->text, sizeof(k->text), "Tester: typed");
  echoArm(w->st, k);
  echoTx(w->st, h2);   // it went out
  w->chan(APP_TXT_PLAIN, 0, 1800000000, "from the phone");
  CHECK(w->st.echo == ECHO_WAIT_TX);
  echoRx(w->st, h2);   // the keyboard one's repeats no longer count anywhere...
  echoRx(w->st, h1);   // ...and nothing counts before ours is transmitted
  CHECK(msgs[0].attempt == 0 && msgs[1].attempt == 0);
  echoTx(w->st, h1);
  echoTx(w->st, h2);   // only the first channel packet after it is ours
  echoRx(w->st, h1);
  echoRx(w->st, h1);
  echoRx(w->st, h2);
  CHECK(msgs[1].attempt == 2 && msgs[0].attempt == 0);   // two repeats, on the app's record only
  // the app sends it again (same packet): one record, the count goes on
  int saves = saves_requested;
  w->chan(APP_TXT_PLAIN, 0, 1800000000, "from the phone");
  CHECK(msg_count == 2 && w->engine.ntx == 2 && w->st.echo == ECHO_COUNT);
  echoTx(w->st, h1);   // it goes out again
  echoRx(w->st, h1);
  CHECK(msgs[1].attempt == 3 && saves_requested > saves);
  // two different messages queued before either is transmitted: which packet is which is unknown, so none counts
  w->chan(APP_TXT_PLAIN, 0, 1800000001, "burst one");
  w->chan(APP_TXT_PLAIN, 0, 1800000001, "burst two");
  CHECK(w->st.echo == ECHO_OFF);
  echoTx(w->st, h1);
  echoTx(w->st, h2);
  echoRx(w->st, h1);
  echoRx(w->st, h2);
  CHECK(msgs[2].attempt == 0 && msgs[3].attempt == 0 && msgs[1].attempt == 3);
  w->chan(APP_TXT_PLAIN, 0, 1800000002, "alone");   // the next one sent on its own counts again
  echoTx(w->st, h2);
  for (int i = 0; i < 120; i++) echoRx(w->st, h2);
  CHECK(msgs[4].attempt == 99);
  // the same message twice before its transmission (on another channel): the same packet, still counted
  w->chan(APP_TXT_PLAIN, 1, 1800000003, "twice");
  w->chan(APP_TXT_PLAIN, 1, 1800000003, "twice");
  CHECK(w->st.echo == ECHO_WAIT_TX);
  echoTx(w->st, h1);
  echoRx(w->st, h1);
  CHECK(msgs[5].attempt == 1 && msg_count == 6);
  // its record gone (its conversation's only one, deleted or pushed out): repeats are dropped, nothing else counts them
  msgRemove(5);
  echoRx(w->st, h1);
  for (int i = 0; i < msg_count; i++) CHECK(msgs[i].attempt == (i == 1 ? 3 : i == 4 ? 99 : 0));
  delete w;
}

// Records as every release since v0.2.0 keeps them in /msgs (raw 188-byte records, no header), written out by hand
// from that layout rather than from this build's struct: ts, sender_ts, ack, deadline (4 bytes each, little-endian),
// conv (7), out, status, attempt, unread, then the text and NULs to 161 bytes.
static void fixtureRecord(uint8_t r[188], const uint8_t head[27], const char* text) {
  memset(r, 0, 188);
  memcpy(r, head, 27);
  memcpy(&r[27], text, strlen(text));
}
// an app DM to contact 0, retried once, then ACKed: ts 1800000100, sender_ts 1800000000, ack (set apart), deadline 0
static const uint8_t FIXTURE_DM[27] = { 0x64, 0xD2, 0x49, 0x6B, 0x00, 0xD2, 0x49, 0x6B, 0, 0, 0, 0, 0, 0, 0, 0,
                                        CONV_DM, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 2, ST_ACKED, 1, 0 };
// an app channel message on channel 0, not re-sent by any repeater yet: ts 1800000100, sender_ts 1800000001
static const uint8_t FIXTURE_CHAN[27] = { 0x64, 0xD2, 0x49, 0x6B, 0x01, 0xD2, 0x49, 0x6B, 0, 0, 0, 0, 0, 0, 0, 0,
                                          CONV_CHANNEL, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 2, ST_SENT, 0, 0 };

// An app resend of a channel message is a packet in the queue like any other: a message sent while it waits can't
// take its hash
static void testAppResendQueued() {
  World* w = new World();
  uint8_t ha[ECHO_HASH_LEN], hb[ECHO_HASH_LEN];
  memset(ha, 0x61, sizeof(ha));
  memset(hb, 0x62, sizeof(hb));
  w->chan(APP_TXT_PLAIN, 0, 1800000000, "again");
  echoTx(w->st, ha);
  w->chan(APP_TXT_PLAIN, 0, 1800000000, "again");   // the app sends it again
  w->chan(APP_TXT_PLAIN, 0, 1800000001, "next");    // and another message before that goes out
  CHECK(msg_count == 2 && w->engine.ntx == 3 && w->st.echo == ECHO_OFF);
  echoTx(w->st, ha);   // the resend
  echoTx(w->st, hb);   // the next one
  echoRx(w->st, ha);
  echoRx(w->st, hb);
  CHECK(msgs[0].attempt == 0 && msgs[1].attempt == 0);
  delete w;
}

static void testPersisted() {
  World* w = new World();
  int saves = saves_requested;
  w->dm(APP_TXT_PLAIN, 0, 1800000000, 0, "persist me");
  CHECK(saves_requested > saves);   // a new record schedules a save
  saves = saves_requested;
  w->dm(APP_TXT_PLAIN, 1, 1800000000, 0, "persist me");
  uint32_t ack = w->lastAck();
  CHECK(saves_requested > saves);   // so does a retry (attempt and expected ACK)
  saves = saves_requested;
  uint32_t seq = msg_seq;
  CHECK(ackRecv(w->st, ack, clock_ms));
  CHECK(saves_requested > saves && msg_seq > seq);   // and an ACK, with a redraw
  w->chan(APP_TXT_PLAIN, 0, 1800000001, "channel line");
  // what store.cpp writes (the records as they are in memory) is byte for byte the fixtures
  uint8_t want[188];
  fixtureRecord(want, FIXTURE_DM, "persist me");
  memcpy(&want[8], &ack, 4);
  CHECK(memcmp(&msgs[0], want, 188) == 0);
  fixtureRecord(want, FIXTURE_CHAN, "Tester: channel line");
  CHECK(memcmp(&msgs[1], want, 188) == 0);
  CHECK(noAppRetries());
  delete w;
}

// Firmware without this change reads app records with the same struct and code it reads its own with: v0.2.0 to
// v0.5.0 all have this layout and read Msg.out only as a bool (git grep at each tag). msgsLoad (store.cpp:199-207 at
// v0.5.0) reads the records raw and turns ST_SENDING into ST_FAILED. Its readers of out, at v0.5.0:
static bool oldShownAsMine(const Msg& m) { return m.out; }                        // ui_screens.cpp:419 "me"
static bool oldNotifies(const Msg& m) { return !m.out; }                          // ui.cpp:373 beep, toast, wake
static bool oldRetries(const Msg& m) { return m.status == ST_SENDING; }           // chat_client.cpp:361
static bool oldShowsRepeats(const Msg& m) { return m.out && m.status == ST_SENT; }   // ui_screens.cpp:438
static bool oldSkipsInDedup(const Msg& m) { return m.out; }                       // chat_client.cpp:258 incoming
static bool oldSkipsInMention(const Msg& m) { return m.out; }                     // ui_screens.cpp:527 @[sender]
static bool oldEchoTestCounts(const Msg& m) { return m.out; }                     // chat_client.cpp:512

static void testOldFirmwareReadsIt() {
  uint8_t file[2 * 188];
  fixtureRecord(file, FIXTURE_DM, "for old firmware");
  fixtureRecord(&file[188], FIXTURE_CHAN, "Tester: channel too");
  Msg loaded[2];
  for (int n = 0; n < 2; n++) {   // msgsLoad
    memcpy(&loaded[n], &file[n * 188], sizeof(Msg));
    if (loaded[n].status == ST_SENDING) loaded[n].status = ST_FAILED;
  }
  for (int n = 0; n < 2; n++) {
    const Msg& m = loaded[n];
    CHECK(oldShownAsMine(m) && !oldNotifies(m) && !oldRetries(m) && oldSkipsInDedup(m) && oldSkipsInMention(m));
    CHECK(m.status <= ST_FAILED && m.status != ST_FAILED);   // STATUS[] has 5 entries (ui_screens.cpp:436)
    CHECK(m.unread == 0 && m.deadline == 0);
  }
  CHECK(loaded[0].status == ST_ACKED && strcmp(loaded[0].text, "for old firmware") == 0);   // "[ok]"
  CHECK(oldShowsRepeats(loaded[1]) && strcmp(loaded[1].text, "Tester: channel too") == 0);   // "[sent]", "[heard N]"
  // v0.5.0's echo test would count an app channel record of its test message's second (this build counts only its own)
  CHECK(oldEchoTestCounts(loaded[1]));
}

static void testNoExtraTransmissions() {
  World* w = new World();
  int commands_sent = 0;
  for (int round = 0; round < 3; round++) {
    for (int a = 0; a < 3; a++) {
      w->dm(APP_TXT_PLAIN, (uint8_t)a, 1800000000 + round, round % 3, "retry me");
      commands_sent++;
    }
    w->chan(APP_TXT_PLAIN, (uint8_t)round, 1800000000 + round, "chan");
    commands_sent++;
    w->engine.loop();
    w->engine.loop();
  }
  // the engine queues one packet per command it accepts: the tap neither repeats nor makes up a command
  CHECK(w->engine.ntx == commands_sent);
  CHECK(w->app.out_n == commands_sent);    // and one reply each
  CHECK(msg_count == 6);
  CHECK(noAppRetries());
  delete w;
}

int main() {
  // messages typed here
  testKeyboardAcks();
  testSameSecond();
  testOneEntryPerAck();
  testAckTableFull();
  testAmbiguityOutlivesEviction();
  testAmbiguousWhenOverwriting();
  testAmbiguityKeptByEither();
  testFullTableOverwritesOldest();
  testAckExpires();
  testRepeatedAttemptRenews();
  testExpiredEntriesReusedFirst();
  testLifetimeAcrossWrap();
  testExpiredStaysExpired();
  testLongIdleKeepsNewEntries();
  testExpiredEntryFreed();
  testFullTableOverwritesOldestAnywhere();
  testExpiredNotAmbiguous();
  testLifetimeOfAttempt();
  testSlowAttemptKeepsItsAck();
  testLifetimeAtTheBound();
  testRenewalKeepsTheLongerWait();
  testFullTableLeastTimeLeft();
  testEvictedRecord();
  testLoadedRecordNotAcked();
  testLoadedPushedOutFirst();
  testHeardAckRemembered();
  testAmbiguousAckRemembered();
  testRememberedMakeRoomFirst();
  testAmbiguousMakeRoomLast();
  testRememberedAcrossWrap();
  testRememberedMixedLifetimes();
  testSweepOverLongUptime();
  testEchoes();
  testEchoSameMessage();
  testEchoQueued();
  testUnterminatedRecord();
  // the phone app's sends
  testDmLogged();
  testDmRejected();
  testReplyNotDelivered();
  testPassThrough();
  testOnlyItsReply();
  testComposed();
  testMalformedFrames();
  testChannelText();
  testDmText();
  testDmRetries();
  testNewSendOrRetry();
  testKeyboardAndAppSameSecond();
  testAppAckTableFull();
  testAppAckExpires();
  testAppDmLifetime();
  testAppEvicted();
  testAmbiguousNotRevivedByAttempt4();
  testAmbiguousOutlivesPressure();
  testLoadedAppRecordSentAgain();
  testPrefixTwins();
  testAppEchoes();
  testAppResendQueued();
  testPersisted();
  testOldFirmwareReadsIt();
  testNoExtraTransmissions();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
