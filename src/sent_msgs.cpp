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

// Who sent a record of ours (SENT_*); 0 for a received one, and for one whose direction is unknown
static uint8_t sentKind(const Msg& m) {
  return m.out == OUT_DEVICE ? SENT_TYPED : m.out == OUT_APP ? SENT_APP : 0;
}

// A record of the message (whoever sent it)
static bool isMessage(const Msg& m, const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash) {
  return m.sender_ts == sender_ts && memcmp(m.conv, conv, CONV_ID_LEN) == 0 && msgTextHash(m) == text_hash;
}

// The newest record of the message sent by one of kinds
static Msg* newestSent(uint8_t kinds, const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash) {
  for (int i = msgCount() - 1; i >= 0; i--) {
    Msg* m = msgAt(i);
    if ((sentKind(*m) & kinds) && isMessage(*m, conv, sender_ts, text_hash)) return m;
  }
  return NULL;
}

Msg* findSent(const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash) {
  return newestSent(SENT_TYPED | SENT_APP, conv, sender_ts, text_hash);
}

// Twice the attempt's wait, within [ACK_LIFETIME_MS, ACK_LIFETIME_MAX_MS] (sent_msgs.h). Any timeout: one whose double
// would pass the bound (or wrap in 32 bits) gets the bound.
uint32_t ackLifetime(uint32_t timeout) {
  if (timeout >= ACK_LIFETIME_MAX_MS / 2) return ACK_LIFETIME_MAX_MS;
  uint32_t life = 2 * timeout;
  return life > ACK_LIFETIME_MS ? life : ACK_LIFETIME_MS;
}

// The time an entry has left: up to its lifetime (its attempt just went out), 0 once it has expired. It is the
// unsigned distance from now to its expiry, right across millis()'s wrap; one beyond the longest lifetime means it
// expired, however long ago (a signed comparison made an entry live again 2^31 ms after it expired). ms never goes
// back: every caller passes millis() in the loop task.
static uint32_t timeLeft(const SentAck& sa, uint32_t ms) {
  uint32_t left = sa.expires - ms;
  return sa.ack != 0 && left <= ACK_LIFETIME_MAX_MS ? left : 0;
}

// An expired entry is freed, so nothing matches it later: the window above alone would see an entry left alone for
// 2^32 ms less the longest lifetime (48.7 days) as live again. Every use of the table frees them first, and
// ChatClient::loop calls this on every pass, so an entry never stays that long.
void ackExpire(SentState& st, uint32_t ms) {
  for (int a = 0; a < MAX_SENT_ACKS; a++) {
    if (timeLeft(st.acks[a], ms) == 0) st.acks[a].ack = 0;
  }
}

static bool sameMessage(const SentAck& a, const SentAck& b) {
  return a.sender_ts == b.sender_ts && a.text_hash == b.text_hash && memcmp(a.conv, b.conv, CONV_ID_LEN) == 0;
}

// The order in which entries make room (sent_msgs.h): free; one of an ambiguous value another entry also holds (the
// value stays remembered); heard; still waited for; last, the only entry left of an ambiguous value
static int roomOrder(const SentState& st, int a) {
  const SentAck& sa = st.acks[a];
  if (sa.ack == 0) return 0;
  if (!sa.ambiguous) return sa.heard ? 2 : 3;
  for (int b = 0; b < MAX_SENT_ACKS; b++) {
    if (b != a && st.acks[b].ack == sa.ack) return 1;
  }
  return 4;
}

// Attempts 4 and up expect the same ACKs as 0-3 (MeshCore hashes attempt & 3; the app makes up to 8): one entry each,
// kept until the latest end of its attempts' lifetimes (a short attempt doesn't cut a long one's wait), and waited for
// again. A new entry takes a free one (expired ones are freed first), else one by roomOrder: of those, the one with
// the least time left, the one nearest its end (with lifetimes of their own not always the oldest).
// An ACK doesn't say who sent it, and its value doesn't depend on the recipient: the same text sent to two contacts
// in the same second expects the same ACK from both. That is seen here, when the second entry is made, and both are
// marked ambiguous for as long as they are kept (heard or not), so it still holds once one of them has gone. A new
// entry that takes the entry of its own value (a full table) keeps that entry's end if later, as a repeat does.
void expectAck(SentState& st, const Msg& m, uint32_t ms, uint32_t timeout) {
  if (m.ack == 0) return;   // 0 marks a free entry
  ackExpire(st, ms);   // from here, an entry is kept or free
  uint32_t life = ackLifetime(timeout);
  SentAck e = {};
  e.ack = m.ack;
  e.sender_ts = m.sender_ts;
  e.text_hash = msgTextHash(m);
  e.expires = ms + life;
  memcpy(e.conv, m.conv, CONV_ID_LEN);
  e.kinds = sentKind(m);
  int slot = -1;
  for (int a = 0; a < MAX_SENT_ACKS; a++) {
    SentAck& sa = st.acks[a];
    if (sa.ack == e.ack && sameMessage(sa, e)) {   // the same attempt again (never a free one: e.ack is not 0)
      if (timeLeft(sa, ms) < life) sa.expires = e.expires;   // kept for the longer wait
      sa.kinds |= e.kinds;
      sa.heard = false;
      return;
    }
    if (slot < 0) {
      slot = a;
    } else {
      int o = roomOrder(st, a), so = roomOrder(st, slot);
      if (o < so || (o == so && timeLeft(sa, ms) < timeLeft(st.acks[slot], ms))) slot = a;   // free ones: the first
    }
  }
  for (int a = 0; a < MAX_SENT_ACKS; a++) {   // kept entries only: an expired one counts for nothing
    SentAck& sa = st.acks[a];
    if (sa.ack == e.ack) sa.ambiguous = e.ambiguous = true;   // another message (or the one replaced)
  }
  if (st.acks[slot].ack == e.ack && timeLeft(st.acks[slot], ms) > life) e.expires = st.acks[slot].expires;
  st.acks[slot] = e;
}

static bool markAcked(Msg* m) {
  if (!m || m->status == ST_ACKED) return false;
  m->status = ST_ACKED;
  return true;
}

// An ACK may belong to any attempt, and over many flood hops it can arrive after a retry or after giving up (within
// the lifetime). It marks this session's records of its message (sent_msgs.h): the same message logged twice (typed
// here and sent by the app in the same second, or typed twice) went on air as the same packet, so the ACK is for
// both. An ambiguous ACK marks nothing. Either way the entries are heard: a later copy changes nothing, and their
// value stays remembered to their end. An ACK is a 32-bit value heard on air: another node's ACK with the value of
// an entry still waited for marks ours too (the protocol can't tell them apart).
bool ackRecv(SentState& st, uint32_t ack, uint32_t ms) {
  if (ack == 0) return false;   // 0 marks a free entry
  ackExpire(st, ms);
  int entry = -1;
  bool ambiguous = false, waited = false;
  for (int a = 0; a < MAX_SENT_ACKS; a++) {
    SentAck& sa = st.acks[a];
    if (sa.ack != ack) continue;
    entry = a;   // the only one, unless ambiguous
    if (sa.ambiguous) ambiguous = true;
    if (!sa.heard) waited = true;
    sa.heard = true;
  }
  if (!waited) return false;   // not ours, or a copy of one heard already
  if (ambiguous) return true;
  const SentAck& sa = st.acks[entry];
  bool changed = false;
  if (sa.kinds & SENT_TYPED) {
    changed |= markAcked(newestSent(SENT_TYPED, sa.conv, sa.sender_ts, sa.text_hash));
    for (int i = 0; i < msgCount(); i++) {   // and one typed twice in the second, both still being retried
      Msg* m = msgAt(i);
      if (m->status == ST_SENDING && sentKind(*m) == SENT_TYPED && isMessage(*m, sa.conv, sa.sender_ts, sa.text_hash))
        changed |= markAcked(m);
    }
  }
  if (sa.kinds & SENT_APP) changed |= markAcked(newestSent(SENT_APP, sa.conv, sa.sender_ts, sa.text_hash));
  if (changed) {
    msgsChanged();
    msg_seq++;   // redraw
  }
  return true;
}

static bool echoIs(const SentState& st, const Msg& m, uint32_t text_hash) {
  return st.echo_ts == m.sender_ts && st.echo_text_hash == text_hash && memcmp(st.echo_conv, m.conv, CONV_ID_LEN) == 0;
}

// Its hash is taken when it is transmitted. While other channel packets of ours are queued too, which transmission is
// which can't be told (the send queue goes by priority, and drops packets when full): repeats are then not counted
// until the queue has emptied. The same message again (an app retry) is the same packet.
void echoArm(SentState& st, const Msg* m) {
  if (st.echo_queued < 255) st.echo_queued++;
  if (!m) {   // a packet that isn't the latest message
    st.echo_mixed = true;
    if (st.echo == ECHO_WAIT_TX) st.echo = ECHO_OFF;
    return;
  }
  uint32_t h = msgTextHash(*m);
  bool same = echoIs(st, *m, h);
  if (!same) {
    if (st.echo_queued > 1) st.echo_mixed = true;
    st.echo_ts = m->sender_ts;
    st.echo_text_hash = h;
    memcpy(st.echo_conv, m->conv, CONV_ID_LEN);
    st.echo_kinds = 0;
  }
  st.echo_kinds |= sentKind(*m);
  if (same && st.echo == ECHO_COUNT) return;   // its hash is known already
  st.echo = st.echo_mixed ? ECHO_OFF : ECHO_WAIT_TX;
}

void echoTx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]) {
  if (st.echo == ECHO_WAIT_TX && !st.echo_mixed) {
    memcpy(st.echo_hash, hash, ECHO_HASH_LEN);
    st.echo = ECHO_COUNT;
  }
  if (st.echo_queued > 0) st.echo_queued--;
  if (st.echo_queued == 0) st.echo_mixed = false;
}

// Every packet of ours has gone out or was dropped: one still waited for will never come
void echoIdle(SentState& st) {
  st.echo_queued = 0;
  st.echo_mixed = false;
  if (st.echo == ECHO_WAIT_TX) st.echo = ECHO_OFF;
}

void echoRx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]) {
  if (st.echo != ECHO_COUNT || memcmp(hash, st.echo_hash, ECHO_HASH_LEN) != 0) return;
  Msg* m = newestSent(st.echo_kinds, st.echo_conv, st.echo_ts, st.echo_text_hash);   // one record per repeat
  if (!m) return;
  if (m->attempt < 99) m->attempt++;
  msgsChanged();
  msg_seq++;
}

// ---- the app's sends, seen on the link

static uint32_t le32(const uint8_t* p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

void appCommand(AppCmd& c, const uint8_t* frame, size_t len) {
  c.len = 0;   // a new read: the previous command has had its reply
  if (len < 2 || len > APP_FRAME_MAX || frame[1] != APP_TXT_PLAIN) return;
  bool dm = frame[0] == APP_CMD_SEND_DM && len > APP_DM_TEXT;
  bool chan = frame[0] == APP_CMD_SEND_CHAN && len >= APP_CHAN_TEXT;
  if (!dm && !chan) return;
  memcpy(c.frame, frame, len);
  c.len = len;
}

bool appReply(AppCmd& c, const uint8_t* frame, size_t len, AppSend& s) {
  size_t n = c.len;
  c.len = 0;   // whatever the engine wrote first was the reply to it
  if (n == 0 || len == 0) return false;
  const uint8_t* cmd = c.frame;
  memset(&s, 0, sizeof(s));
  s.sender_ts = le32(&cmd[3]);
  if (cmd[0] == APP_CMD_SEND_DM) {
    if (frame[0] != APP_RESP_SENT || len != APP_SENT_LEN) return false;
    s.dm = true;
    s.attempt = cmd[2];
    memcpy(s.key, &cmd[7], APP_KEY_LEN);
    s.ack = le32(&frame[2]);
    s.timeout = le32(&frame[6]);
    s.text = &cmd[APP_DM_TEXT];
    const uint8_t* nul = (const uint8_t*)memchr(s.text, 0, n - APP_DM_TEXT);   // the engine sends up to here
    s.text_len = nul ? (size_t)(nul - s.text) : n - APP_DM_TEXT;
    return s.text_len <= MSG_TEXT_LEN;   // the engine refuses longer text, so this is just in case
  }
  if (frame[0] != APP_RESP_OK || len != 1) return false;
  s.channel = cmd[2];
  s.text = &cmd[APP_CHAN_TEXT];
  s.text_len = n - APP_CHAN_TEXT;
  return true;
}

// ---- the app's sends, logged

Msg* logAppSend(SentState& st, const AppSend& s, const uint8_t chan_conv[], const char* node_name, uint32_t now,
                uint32_t ms) {
  uint8_t conv[CONV_ID_LEN];
  char text[MSG_TEXT_LEN + 1];
  if (s.dm) {
    if (s.text_len > MSG_TEXT_LEN) return NULL;
    conv[0] = CONV_DM;   // as convOfContact
    memcpy(&conv[1], s.key, APP_KEY_LEN);
    memcpy(text, s.text, s.text_len);
    text[s.text_len] = 0;
  } else {
    // as it goes on air (BaseChatMesh::sendGroupMessage): "<name>: <text>", the text cut to MAX_TEXT_LEN in all
    memcpy(conv, chan_conv, CONV_ID_LEN);
    size_t name_len = 0;
    while (name_len < MSG_TEXT_LEN - 2 && node_name[name_len]) name_len++;
    size_t prefix = name_len + 2, len = s.text_len;
    if (prefix + len > MSG_TEXT_LEN) len = MSG_TEXT_LEN - prefix;
    memcpy(text, node_name, name_len);
    text[name_len] = ':';
    text[name_len + 1] = ' ';
    memcpy(&text[prefix], s.text, len);
    text[prefix + len] = 0;   // a NUL in the text ends it here as it does for every receiver
  }

  Msg* m = NULL;
  for (int i = msgCount() - 1; i >= 0 && !m; i--) {
    Msg* d = msgAt(i);
    if (d->out == OUT_APP && d->sender_ts == s.sender_ts && memcmp(d->conv, conv, CONV_ID_LEN) == 0 &&
        strncmp(d->text, text, sizeof(d->text)) == 0) m = d;
  }
  if (m) {   // the app sent it again: still one message. Its status stays (an ACKed one stays ACKed)
    if (s.dm) {
      m->attempt = s.attempt;
      m->ack = s.ack;
      msgsChanged();
    }
  } else {
    m = msgAdd();
    memcpy(m->conv, conv, CONV_ID_LEN);
    m->ts = now;
    m->sender_ts = s.sender_ts;
    m->out = OUT_APP;
    m->status = ST_SENT;
    if (s.dm) {
      m->attempt = s.attempt;
      m->ack = s.ack;
    }
    memcpy(m->text, text, strlen(text) + 1);
  }
  if (s.dm) expectAck(st, *m, ms, s.timeout);
  else echoArm(st, m);
  return m;
}
