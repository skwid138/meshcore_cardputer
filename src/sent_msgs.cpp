#include <string.h>
#include "sent_msgs.h"

// ---- outgoing records

// FNV-1a over the record's text (bounded: a record loaded from flash is not trusted to hold a NUL)
uint32_t msgTextHash(const Msg& m) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < sizeof(m.text) && m.text[i]; i++) {
    h ^= (uint8_t)m.text[i];
    h *= 16777619u;
  }
  return h;
}

static bool isSent(const Msg& m, const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash) {
  return m.out && m.sender_ts == sender_ts && memcmp(m.conv, conv, CONV_ID_LEN) == 0 && msgTextHash(m) == text_hash;
}

Msg* findSent(const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash) {
  for (int i = msgCount() - 1; i >= 0; i--) {
    if (isSent(*msgAt(i), conv, sender_ts, text_hash)) return msgAt(i);
  }
  return NULL;
}

// Attempts 4 and up expect the same ACKs as 0-3 (MeshCore hashes attempt & 3; the app makes up to 8): one entry each.
void expectAck(SentState& st, const Msg& m) {
  if (m.ack == 0) return;   // 0 marks a free entry
  uint32_t h = msgTextHash(m);
  for (int a = 0; a < MAX_SENT_ACKS; a++) {
    const SentAck& sa = st.acks[a];
    if (sa.ack == m.ack && sa.sender_ts == m.sender_ts && sa.text_hash == h &&
        memcmp(sa.conv, m.conv, CONV_ID_LEN) == 0) return;
  }
  SentAck& sa = st.acks[st.ack_next];
  st.ack_next = (st.ack_next + 1) % MAX_SENT_ACKS;
  sa.ack = m.ack;
  sa.sender_ts = m.sender_ts;
  sa.text_hash = h;
  memcpy(sa.conv, m.conv, CONV_ID_LEN);
}

// An ACK may belong to any attempt, and over many flood hops it can arrive after a retry or after giving up. It marks
// every record of its message: the same message logged twice (typed here and sent by the app in the same second)
// went on air as the same packet, so the ACK is for both.
bool ackRecv(SentState& st, uint32_t ack) {
  for (int a = 0; a < MAX_SENT_ACKS; a++) {
    SentAck& sa = st.acks[a];
    if (sa.ack == 0 || sa.ack != ack) continue;
    bool changed = false;
    for (int i = 0; i < msgCount(); i++) {
      Msg* m = msgAt(i);
      if (m->status != ST_ACKED && isSent(*m, sa.conv, sa.sender_ts, sa.text_hash)) {
        m->status = ST_ACKED;
        changed = true;
      }
    }
    if (changed) {
      msgsChanged();
      msg_seq++;   // redraw
    }
    sa.ack = 0;   // the same ACK can arrive more than once
    return true;
  }
  return false;
}

static bool echoIs(const SentState& st, const Msg& m, uint32_t text_hash) {
  return st.echo_ts == m.sender_ts && st.echo_text_hash == text_hash && memcmp(st.echo_conv, m.conv, CONV_ID_LEN) == 0;
}

// Its hash is taken when it is transmitted. If another message is queued before that, which transmission is which
// can't be told: repeats are not counted until a message is sent on its own. The same message again (an app retry)
// is the same packet, so it changes nothing.
void echoArm(SentState& st, const Msg& m) {
  uint32_t h = msgTextHash(m);
  if (st.echo != ECHO_OFF && echoIs(st, m, h)) return;
  if (st.echo == ECHO_WAIT_TX) {
    st.echo = ECHO_OFF;
    return;
  }
  st.echo = ECHO_WAIT_TX;
  st.echo_ts = m.sender_ts;
  st.echo_text_hash = h;
  memcpy(st.echo_conv, m.conv, CONV_ID_LEN);
}

void echoTx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]) {
  if (st.echo != ECHO_WAIT_TX) return;
  memcpy(st.echo_hash, hash, ECHO_HASH_LEN);
  st.echo = ECHO_COUNT;
}

void echoRx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]) {
  if (st.echo != ECHO_COUNT || memcmp(hash, st.echo_hash, ECHO_HASH_LEN) != 0) return;
  Msg* m = findSent(st.echo_conv, st.echo_ts, st.echo_text_hash);   // one record per repeat: never counted twice
  if (!m) return;
  if (m->attempt < 99) m->attempt++;
  msgsChanged();
  msg_seq++;
}
