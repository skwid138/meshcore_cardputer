// Host tests for src/msg_record.cpp (no Arduino, no hardware): ./test/host/run.sh
//
// Records are written byte by byte at /msgs' frozen offsets, the way a file holds them, so a change to Msg's layout
// fails here too. Each loaded record then goes through what the UI does with it (ui_screens.cpp buildChatLines):
// the status table and the text as a C string. All text is synthetic.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/msg_record.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

// ---- a record as it is stored (msg_log.h: frozen since v0.2.0)

#define REC_LEN 188
enum { AT_TS = 0, AT_SENDER_TS = 4, AT_ACK = 8, AT_DEADLINE = 12, AT_CONV = 16, AT_OUT = 23, AT_STATUS = 24,
       AT_ATTEMPT = 25, AT_UNREAD = 26, AT_TEXT = 27, TEXT_BYTES = 161 };

struct Fixture { uint8_t conv0, out, status, attempt, unread; const char* text; };

static void put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }   // the device is little-endian, as is the host

static void fixtureRecord(uint8_t rec[REC_LEN], const Fixture& f) {
  memset(rec, 0, REC_LEN);
  put32(&rec[AT_TS], 1797000000u);
  put32(&rec[AT_SENDER_TS], 1797000001u);
  put32(&rec[AT_ACK], 0x12345678u);
  put32(&rec[AT_DEADLINE], 0);
  rec[AT_CONV] = f.conv0;
  for (int i = 1; i < 7; i++) rec[AT_CONV + i] = (uint8_t)(0xA0 + i);
  rec[AT_OUT] = f.out;
  rec[AT_STATUS] = f.status;
  rec[AT_ATTEMPT] = f.attempt;
  rec[AT_UNREAD] = f.unread;
  if (f.text) memcpy(&rec[AT_TEXT], f.text, strlen(f.text) + 1);
}

// The record alone in a heap block of exactly its size, so ASan reports any read past it.
static Msg* loadAlone(const uint8_t rec[REC_LEN], bool* kept) {
  Msg* m = (Msg*)malloc(sizeof(Msg));
  memcpy(m, rec, REC_LEN);
  *kept = msgLoaded(*m);
  return m;
}

// What the chat screen does with a record (ui_screens.cpp buildChatLines): the status table (5 entries) and the
// text as a C string. A status past the table or a text without its NUL fails here (UBSan, ASan).
static const char* STATUS[] = { "", " [..]", "", " [ok]", " [x]" };
static size_t drawn(const Msg& m) {
  char st[16];
  strcpy(st, STATUS[m.status]);
  const char* p = strstr(m.text, ": ");
  return strlen(st) + strlen(m.text) + (p ? 1 : 0);
}

// The status the chat screen shows after the sender (ui_screens.cpp buildChatLines, the same branches): a channel
// message of ours that went out shows the repeaters heard re-sending it, everything else the table.
static void shown(const Msg& m, char st[16]) {
  if (m.conv[0] == CONV_CHANNEL && m.out && m.status == ST_SENT) {
    if (m.attempt) snprintf(st, 16, " [heard %d]", m.attempt); else strcpy(st, " [sent]");
  } else {
    strcpy(st, STATUS[m.status]);
  }
}

// The values of out that are written: 0 received, 1 typed here, 2 sent by the phone app through this device (the
// app-send logging; v0.5.0 and older read any non-zero value as "sent by us").
static bool knownSent(int out) { return out == 1 || out == 2; }

// ---- tests

// Every record this firmware writes loads byte for byte unchanged, except a DM retry in progress, which fails:
// received (ST_RECV); a DM typed here (in progress, ACKed or given up; its retry number); a channel message typed here
// (sent or failed; up to 99 repeats heard); an app DM (sent, then ACKed; the app's attempt number, any byte); an app
// channel message (sent; repeats heard).
static void testValidRecordsUnchanged() {
  const Fixture kinds[] = {
    { CONV_DM, 0, ST_RECV, 0, 1, NULL },        { CONV_CHANNEL, 0, ST_RECV, 0, 1, NULL },
    { CONV_DM, 1, ST_SENDING, 1, 0, NULL },     { CONV_DM, 1, ST_ACKED, 2, 0, NULL },
    { CONV_DM, 1, ST_FAILED, 2, 0, NULL },      { CONV_DM, 1, ST_FAILED, 0, 0, NULL },
    { CONV_CHANNEL, 1, ST_SENT, 0, 0, NULL },   { CONV_CHANNEL, 1, ST_SENT, 99, 0, NULL },
    { CONV_CHANNEL, 1, ST_FAILED, 0, 0, NULL }, { CONV_DM, 2, ST_SENT, 0, 0, NULL },
    { CONV_DM, 2, ST_SENT, 255, 0, NULL },      { CONV_DM, 2, ST_ACKED, 7, 0, NULL },
    { CONV_CHANNEL, 2, ST_SENT, 0, 0, NULL },   { CONV_CHANNEL, 2, ST_SENT, 42, 0, NULL },
  };
  char longest[MSG_TEXT_LEN + 1];
  memset(longest, 'y', MSG_TEXT_LEN);
  longest[MSG_TEXT_LEN] = 0;
  const char* texts[] = { "", "hello", "Tester: on the channel", longest };
  for (Fixture f : kinds)
    for (const char* text : texts) {
      f.text = text;
      uint8_t rec[REC_LEN];
      fixtureRecord(rec, f);
      bool kept;
      Msg* m = loadAlone(rec, &kept);
      CHECK(kept);
      uint8_t want[REC_LEN];
      memcpy(want, rec, REC_LEN);
      if (f.status == ST_SENDING) want[AT_STATUS] = ST_FAILED;
      CHECK(memcmp(m, want, REC_LEN) == 0);
      CHECK(drawn(*m) > 0 || text[0] == 0);
      free(m);
    }
}

// A message we sent keeps a status this firmware can give it in its conversation: sent or failed, and ACKed in a DM
// (channels have no ACKs). Any other (a received-only status, a retry in progress, ACKed on a channel, unknown) is not
// evidence of anything: it shows as failed, never as delivered. Nothing else changes.
static void testSentStatusByConversation() {
  const uint8_t convs[] = { CONV_DM, CONV_CHANNEL };
  const uint8_t statuses[] = { ST_RECV, ST_SENDING, ST_SENT, ST_ACKED, ST_FAILED, ST_FAILED + 1, 0x80, 0xFF };
  for (uint8_t conv0 : convs)
    for (uint8_t out = 1; out <= 2; out++)
      for (uint8_t status : statuses) {
        uint8_t rec[REC_LEN];
        fixtureRecord(rec, { conv0, out, status, 5, 0, "ours" });
        bool kept;
        Msg* m = loadAlone(rec, &kept);
        CHECK(kept);
        bool keeps = status == ST_SENT || status == ST_FAILED || (status == ST_ACKED && conv0 == CONV_DM);
        CHECK(m->status == (keeps ? status : ST_FAILED));
        rec[AT_STATUS] = m->status;
        CHECK(memcmp(m, rec, REC_LEN) == 0);
        free(m);
      }
}

// An out value no release writes (3 and up): the direction byte itself is damaged or foreign. Every release reads a
// non-zero out as "sent by us", so it stays ours (out unchanged, so firmware that reads it reads the same), but
// nothing in the record is evidence of its fate: it shows as failed, never as delivered, sent or pending.
static void testUnknownDirection() {
  const uint8_t outs[] = { 3, 4, 0x10, 0x7F, 0x80, 0xEE, 0xFF };
  const uint8_t convs[] = { CONV_DM, CONV_CHANNEL };
  const uint8_t statuses[] = { ST_RECV, ST_SENDING, ST_SENT, ST_ACKED, ST_FAILED, 0xFF };
  for (uint8_t out : outs)
    for (uint8_t conv0 : convs)
      for (uint8_t status : statuses) {
        uint8_t rec[REC_LEN];
        fixtureRecord(rec, { conv0, out, status, 0, 0, "Tester: whose?" });
        bool kept;
        Msg* m = loadAlone(rec, &kept);
        CHECK(kept);
        CHECK(m->out == out && m->status == ST_FAILED);
        char st[16];
        shown(*m, st);
        CHECK(strcmp(st, " [x]") == 0);
        rec[AT_STATUS] = ST_FAILED;
        CHECK(memcmp(m, rec, REC_LEN) == 0);
        free(m);
      }
}

// A channel message of ours shows the repeaters heard re-sending it, up to 99 (the count stops there in every
// release). A larger count was never written: it shows none ([sent]). A DM's attempt number is not shown (and an app
// DM's is the app's, any byte): unchanged, as is a received record's.
static void testRepeatCount() {
  const uint8_t counts[] = { 0, 1, 99, 100, 0xC8, 0xFF };
  const uint8_t convs[] = { CONV_DM, CONV_CHANNEL };
  for (uint8_t out = 0; out <= 2; out++)
    for (uint8_t count : counts)
      for (uint8_t conv0 : convs) {
        uint8_t rec[REC_LEN];
        fixtureRecord(rec, { conv0, out, out ? (uint8_t)ST_SENT : (uint8_t)ST_RECV, count, 0, "Tester: repeated" });
        bool kept;
        Msg* m = loadAlone(rec, &kept);
        CHECK(kept);
        bool cleared = out && conv0 == CONV_CHANNEL && count > 99;
        CHECK(m->attempt == (cleared ? 0 : count));
        rec[AT_ATTEMPT] = m->attempt;
        CHECK(memcmp(m, rec, REC_LEN) == 0);
        if (out && conv0 == CONV_CHANNEL) {
          char st[16], want[16];
          shown(*m, st);
          if (m->attempt) snprintf(want, sizeof(want), " [heard %d]", count); else strcpy(want, " [sent]");
          CHECK(strcmp(st, want) == 0);
        }
        free(m);
      }
}

// Every combination of direction and status a record can hold, in both kinds of conversation: received stays
// received (and shows no status), and a record shows as delivered ([ok]) or heard ([heard N]) only when it is a
// message of ours that this firmware can have marked so. The status always indexes the table.
static void testNeverShowsDelivered() {
  const uint8_t convs[] = { CONV_DM, CONV_CHANNEL };
  const uint8_t counts[] = { 0, 1, 99, 100, 0xFF };
  int shown_ok = 0, shown_heard = 0;
  for (uint8_t conv0 : convs)
    for (int out = 0; out < 256; out++)
      for (int status = 0; status < 256; status++)
        for (uint8_t count : counts) {
          uint8_t rec[REC_LEN];
          fixtureRecord(rec, { conv0, (uint8_t)out, (uint8_t)status, count, 1, "Tester: any" });
          Msg m;
          memcpy(&m, rec, REC_LEN);
          if (!msgLoaded(m)) {
            CHECK(false);
            continue;
          }
          CHECK(m.status <= ST_FAILED && m.out == out);
          char st[16];
          shown(m, st);
          if (out == 0) CHECK(m.status == ST_RECV && st[0] == 0);
          if (strcmp(st, " [ok]") == 0) {
            shown_ok++;
            CHECK(conv0 == CONV_DM && knownSent(out) && status == ST_ACKED);
          }
          if (strncmp(st, " [heard", 7) == 0) {
            shown_heard++;
            CHECK(conv0 == CONV_CHANNEL && knownSent(out) && status == ST_SENT && count >= 1 && count <= 99);
          }
          CHECK(strcmp(st, " [..]") != 0);   // a retry never survives a reboot
        }
  CHECK(shown_ok == 2 * 5 && shown_heard == 2 * 2);   // the cases above do show (the check isn't vacuous)
}

// A text without its NUL ends at the record's last byte: nothing reads past the record, and only that byte changes.
static void testUnterminatedText() {
  uint8_t rec[REC_LEN];
  fixtureRecord(rec, { CONV_CHANNEL, 0, ST_RECV, 0, 1, NULL });
  memset(&rec[AT_TEXT], 'x', TEXT_BYTES);   // no NUL anywhere in the text
  bool kept;
  Msg* m = loadAlone(rec, &kept);
  CHECK(kept);
  CHECK(strlen(m->text) == MSG_TEXT_LEN);
  CHECK(memcmp(m, rec, REC_LEN - 1) == 0 && ((uint8_t*)m)[REC_LEN - 1] == 0);
  CHECK(drawn(*m) == MSG_TEXT_LEN);
  free(m);
}

// A status no release writes: one we sent shows as failed, one we received as received (not as a failure).
static void testUnknownStatus() {
  const uint8_t bad[] = { ST_FAILED + 1, 7, 0x7F, 0x80, 0xFF };
  for (uint8_t status : bad) {
    for (uint8_t out = 0; out <= 2; out++) {
      uint8_t rec[REC_LEN];
      fixtureRecord(rec, { CONV_DM, out, status, 0, 0, "status from elsewhere" });
      bool kept;
      Msg* m = loadAlone(rec, &kept);
      CHECK(kept);
      CHECK(m->status == (out ? ST_FAILED : ST_RECV));
      CHECK(drawn(*m) > 0);
      rec[AT_STATUS] = m->status;
      CHECK(memcmp(m, rec, REC_LEN) == 0);   // nothing else changed
      free(m);
    }
  }
}

// A received record with any status but ST_RECV (only our own messages have a send status, and no release writes
// one on a received record) loads as received: it never shows as a failed or pending send.
static void testReceivedIsReceived() {
  const uint8_t convs[] = { CONV_DM, CONV_CHANNEL };
  const uint8_t statuses[] = { ST_SENDING, ST_SENT, ST_ACKED, ST_FAILED, ST_FAILED + 1, 0xFF };
  for (uint8_t conv0 : convs) {
    for (uint8_t status : statuses) {
      uint8_t rec[REC_LEN];
      fixtureRecord(rec, { conv0, 0, status, 2, 1, "from someone" });
      bool kept;
      Msg* m = loadAlone(rec, &kept);
      CHECK(kept);
      CHECK(m->status == ST_RECV);
      rec[AT_STATUS] = ST_RECV;
      CHECK(memcmp(m, rec, REC_LEN) == 0);   // nothing else changed
      free(m);
    }
  }
}

// A conversation type that is neither a DM nor a channel: no release writes one (the inbox listed it as an unknown
// contact), so it is dropped.
static void testUnknownConversation() {
  const uint8_t bad[] = { 0, 3, 4, 0x7F, 0xFF };
  for (uint8_t conv0 : bad) {
    uint8_t rec[REC_LEN];
    fixtureRecord(rec, { conv0, 1, ST_SENT, 0, 0, "nowhere" });
    bool kept;
    Msg* m = loadAlone(rec, &kept);
    CHECK(!kept);
    free(m);
  }
}

// Erased flash (0xFF) and zeroed bytes are not records.
static void testBlankRecords() {
  const int fills[] = { 0x00, 0xFF };
  for (int fill : fills) {
    uint8_t rec[REC_LEN];
    memset(rec, fill, REC_LEN);
    bool kept;
    Msg* m = loadAlone(rec, &kept);
    CHECK(!kept);
    free(m);
  }
}

// Everything damaged at once: the record is still safe to draw.
static void testAllFieldsDamaged() {
  uint8_t rec[REC_LEN];
  fixtureRecord(rec, { CONV_CHANNEL, 0xEE, 0xEE, 0xEE, 0xEE, NULL });
  memset(&rec[AT_TEXT], ':', TEXT_BYTES);
  bool kept;
  Msg* m = loadAlone(rec, &kept);
  CHECK(kept && m->status == ST_FAILED && strlen(m->text) == MSG_TEXT_LEN);
  CHECK(m->out == 0xEE && m->attempt == 0);   // ours (non-zero), and a repeat count no release writes is none
  CHECK(drawn(*m) > 0);
  free(m);
}

// msgsLoad() reads whole records into the log and keeps the ones msgLoaded() accepts, in file order.
static void testFileOfMixedRecords() {
  const Fixture file[] = {
    { CONV_DM, 1, ST_ACKED, 0, 0, "first" },
    { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, "erased" },
    { CONV_CHANNEL, 0, ST_RECV, 0, 1, "Tester: second" },
    { 9, 1, ST_SENT, 0, 0, "unknown conversation" },
    { CONV_DM, 1, ST_SENDING, 2, 0, "third" },
  };
  const int n = sizeof(file) / sizeof(file[0]);
  uint8_t bytes[n * REC_LEN];
  for (int i = 0; i < n; i++) fixtureRecord(&bytes[i * REC_LEN], file[i]);
  Msg msgs[MSG_LOG_SIZE];
  int count = 0;
  for (int i = 0; i < n && count < MSG_LOG_SIZE; i++) {   // store.cpp msgsLoad()
    memcpy(&msgs[count], &bytes[i * REC_LEN], sizeof(Msg));
    if (msgLoaded(msgs[count])) count++;
  }
  CHECK(count == 3);
  CHECK(strcmp(msgs[0].text, "first") == 0 && msgs[0].status == ST_ACKED);
  CHECK(strcmp(msgs[1].text, "Tester: second") == 0 && msgs[1].status == ST_RECV);
  CHECK(strcmp(msgs[2].text, "third") == 0 && msgs[2].status == ST_FAILED);
}

int main() {
  testValidRecordsUnchanged();
  testSentStatusByConversation();
  testUnknownDirection();
  testRepeatCount();
  testNeverShowsDelivered();
  testUnterminatedText();
  testUnknownStatus();
  testReceivedIsReceived();
  testUnknownConversation();
  testBlankRecords();
  testAllFieldsDamaged();
  testFileOfMixedRecords();
  if (failures) {
    printf("  %d check(s) failed\n", failures);
    return 1;
  }
  printf("  all passed\n");
  return 0;
}
