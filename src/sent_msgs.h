#pragma once
// Our outgoing messages in the log: the ACKs our DMs wait for, the repeats of our latest channel message, and the
// text the phone app sends through this device. No Arduino here, so it is tested on the host (test/host).

#include "msg_log.h"

// ---- outgoing records: DM ACKs and channel repeats

#define MAX_SENT_ACKS  16   // expected ACKs of recent DM attempts (each attempt has its own)
// An expected ACK is kept for a lifetime that follows its attempt (ackLifetime), from when the attempt went out
// (millis()); then it matches nothing. MeshCore estimates how long an attempt waits for its ACK (sendMessage's
// est_timeout, which the app gets in RESP_CODE_SENT): 500 ms + 16 x the packet's airtime for a flood attempt, and
// 500 ms + (6 x airtime + 250 ms) x (hops + 1) for a direct one (MyMesh.cpp calcFloodTimeoutMillisFor,
// calcDirectTimeoutMillisFor). An entry is kept twice that: the wait, then as long again for a late ACK (delays on air
// come in airtimes, as the estimate does: packets queued ahead, repeaters' retransmit delays). Bounded:
// - at least ACK_LIFETIME_MS, so a late ACK still counts at the presets: a flood attempt there waits about a minute
//   (a long DM at SF11, 125 kHz), and every attempt that waits up to 5 minutes gets this;
// - at most ACK_LIFETIME_MAX_MS, which keeps the expiry window (timeLeft) far below 2^31 ms. That is longer than any
//   attempt the engine can make waits (about 20 hours: a direct one over 63 hops at SF12, 7 kHz, CR 4/8, estimated),
//   so an attempt never loses its entry while it still waits; past 12 hours of wait the late-ACK margin is cut.
// An ACK later than that is dropped. The engine's own table of an app DM's ACKs has no lifetime (MyMesh.cpp
// expected_ack_table): it still tells the app of a later ACK, so the app can show a DM delivered that this log doesn't
// mark [ok]. (Likewise for an ambiguous ACK: the engine confirms its first match, this log marks neither.)
#define ACK_LIFETIME_MS      600000UL     // 10 minutes
#define ACK_LIFETIME_MAX_MS  86400000UL   // 24 hours
#define ECHO_HASH_LEN  8    // MeshCore's MAX_HASH_SIZE: a packet hash, the same at every hop

// A message is known by its conversation, sender timestamp and text: one second can carry several messages. The text
// is kept as a 32-bit hash, so two different texts with the same hash, conversation and second can't be told apart:
// an ACK of either marks both delivered (a typed one is then no longer retried), and repeats of either count on the
// newer one. Accepted: about 2^-32 per such pair (logAppSend still compares the app's texts in full).
//
// Only records of this session are marked or counted. An ACK marks, for each kind of sender that expected it (typed
// here, the app), the newest record of its message of that kind, and any typed one still being retried; repeats count
// on the newest record of the latest channel message of a kind that sent it. That is the record that expected it:
// store.cpp loads the log before anything is sent, appends, and removes a conversation's oldest record first (or the
// whole conversation), so an older record of the same message (loaded from flash: an earlier session's, with the
// clock restarted from the same value) never comes first and is gone before it. A loaded record changes only when the
// app sends that message again (logAppSend updates it), and a record whose direction is unknown (Msg.out other than
// OUT_DEVICE or OUT_APP: damaged or another firmware's) never.
enum { SENT_TYPED = 1, SENT_APP = 2 };   // kinds of sender of a message of ours (Msg.out OUT_DEVICE, OUT_APP)

// An entry stays for its whole lifetime, also once its ACK has come (heard): its value is remembered, so another
// message expecting the same value later is ambiguous too, and no copy of the first ACK can mark it. When the table
// is full, a new entry takes, of the first kind there is, the one with the least time left:
// - one whose ambiguous value another entry also holds: nothing is forgotten;
// - a heard one: its value is forgotten (then, as for a copy heard after the lifetime, a copy of its ACK is taken
//   for a later message with the same value);
// - one still waited for: its ACK is then missed (a typed DM is retried, an app DM isn't marked);
// - last, the only entry left of an ambiguous value. Forgetting it would let a copy of the ambiguous ACK mark a
//   message expecting the value again (the app's attempt 4, a typed retry, the same text to another contact), and
//   stop a typed one's retries.
// So each ambiguous value kept costs one entry for attempts waiting for their ACK, for as long as it is kept (at
// least ACK_LIFETIME_MS). With every entry such a value, one attempt waits at a time, and a new one makes the value
// with the least time left forgotten, unless the new one expects that value itself: it then takes the value's entry
// and keeps its end, if later.
struct SentAck {
  uint32_t ack, sender_ts, text_hash;
  uint32_t expires;          // millis(): its lifetime after the attempt went out (the latest such, of its attempts)
  uint8_t  conv[CONV_ID_LEN];
  uint8_t  kinds : 2;        // SENT_*: who sent the message expecting it
  uint8_t  ambiguous : 1;    // another message expected the same ACK value while this one was kept
  uint8_t  heard : 1;        // its ACK came (or one that marked nothing, ambiguous) since an attempt last expected it
};
enum { ECHO_OFF, ECHO_WAIT_TX, ECHO_COUNT };

struct SentState {
  SentAck acks[MAX_SENT_ACKS];   // free: ack 0 (expired ones are freed)
  // our latest channel message, to count repeaters re-sending it (like the apps' "heard N repeats"): its packet hash
  // is taken when it is transmitted (echoTx), then received packets with that hash are its repeats
  uint8_t  echo;          // ECHO_*
  uint8_t  echo_queued;   // channel packets of ours queued and not transmitted yet
  bool     echo_mixed;    // ... and not all of them the latest message: a transmission can't be told apart
  uint8_t  echo_kinds;    // SENT_*: who sent the latest one
  uint8_t  echo_hash[ECHO_HASH_LEN], echo_conv[CONV_ID_LEN];
  uint32_t echo_ts, echo_text_hash;
};

uint32_t msgTextHash(const Msg& m);
Msg* findSent(const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash);   // newest record of ours, or NULL
uint32_t ackLifetime(uint32_t timeout);   // how long an attempt's entry is kept: timeout = its est_timeout (ms)
// A DM attempt went out at ms: m.ack is the ACK it expects, timeout how long it waits for it (est_timeout)
void expectAck(SentState& st, const Msg& m, uint32_t ms, uint32_t timeout);
bool ackRecv(SentState& st, uint32_t ack, uint32_t ms);   // true = one waited for: its message is ACKed (if logged
                                                          // and not ambiguous)
void ackExpire(SentState& st, uint32_t ms);   // frees expired entries (ChatClient::loop, every pass)
void echoArm(SentState& st, const Msg* m);       // a channel message was just queued to send (NULL: one not logged)
void echoTx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]);   // a channel packet of ours was transmitted
void echoRx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]);   // a channel packet was received
void echoIdle(SentState& st);                    // the engine has nothing queued to send

// ---- the phone app's sends
//
// MeshCore's companion engine sends a text message for the app and tells only the app: MyMesh::handleCmdFrame has
// no listener callback for it. So the engine's link to the app is watched instead (AppSendTap): a plain text send
// command from the app, then the engine's reply to that command. Only a reply accepting it logs the message, and
// whether the reply reaches the app makes no difference (the engine has queued the message either way).
// Accepted is neither transmitted nor delivered: the engine queues one packet per accepted command, the radio sends
// it at most once (not at all if the send queue drops it), and an app DM shows "[ok]" only once an ACK it expects is
// heard, like ours. The app owns its retries (each one a new command, packet and expected ACK), so it is logged as
// sent, never ST_SENDING (checkDMRetries would send it again).

// The engine's frames: examples/companion_radio/MyMesh.cpp at the pinned MeshCore (companion protocol v14;
// chat_client.cpp stops the build if the version changes, so these get checked again)

#define APP_FRAME_MAX      176   // MAX_FRAME_SIZE (BaseSerialInterface.h)
#define APP_CMD_SEND_DM    2     // CMD_SEND_TXT_MSG: [2][txt type][attempt][sender ts:4][key prefix:6][text...]
#define APP_CMD_SEND_CHAN  3     // CMD_SEND_CHANNEL_TXT_MSG: [3][txt type][channel][sender ts:4][text...], no NUL
#define APP_DM_TEXT        13    // where a DM command's text starts (the engine needs at least one byte of it)
#define APP_CHAN_TEXT      7     // where a channel command's text starts
#define APP_RESP_OK        0     // RESP_CODE_OK: [0], the reply that accepts a channel message
#define APP_RESP_SENT      6     // RESP_CODE_SENT: [6][flood][expected ack:4][timeout:4], the reply that accepts a DM
#define APP_SENT_LEN       10
#define APP_TXT_PLAIN      0     // TXT_TYPE_PLAIN; CLI commands and signed text are not logged
#define APP_KEY_LEN        6     // the recipient's public key prefix: the engine finds the contact by it

static_assert(APP_KEY_LEN == CONV_ID_LEN - 1, "a DM's conversation id is the recipient's key prefix");

struct AppSend {             // a text message the engine accepted from the app
  bool     dm;               // else a channel message
  uint8_t  channel;          // channel message: its channel index
  uint8_t  attempt;          // DM: the app's attempt number
  uint8_t  key[APP_KEY_LEN]; // DM: the recipient's public key prefix
  uint32_t sender_ts;        // the app's timestamp (it goes on air)
  uint32_t ack;              // DM: the ACK the engine expects
  uint32_t timeout;          // DM: how long the engine reckons the attempt waits for it (est_timeout, ms)
  const uint8_t* text;       // in the command, which is not NUL-terminated; valid until the next command is read
  size_t   text_len;         // DM: up to the first NUL, as much as the engine sends
};

// The app's latest text send command, until the engine replies. The engine handles a command as soon as it reads it,
// and replies before reading another (MyMesh::checkSerialInterface), so the first frame written after it is its reply.
struct AppCmd { uint8_t frame[APP_FRAME_MAX]; size_t len; };   // len 0 = none waiting

void appCommand(AppCmd& c, const uint8_t* frame, size_t len);   // every read from the app (len 0: nothing came)
bool appReply(AppCmd& c, const uint8_t* frame, size_t len, AppSend& s);   // every write to it; true = s was sent

// The engine's link to the app (MeshCore's BaseSerialInterface; a fake one in host tests), passed through unchanged:
// no frame is added, held back or altered, and every call returns what the app's link returned.
template <class Link> class AppSendTap : public Link {
  Link& app;
  AppCmd cmd = {};
  void (*sent)(const AppSend& s);

public:
  AppSendTap(Link& link, void (*on_sent)(const AppSend& s)) : app(link), sent(on_sent) { }
  void enable() override { app.enable(); }
  void disable() override { app.disable(); }
  bool isEnabled() const override { return app.isEnabled(); }
  bool isConnected() const override { return app.isConnected(); }
  void loop() override { app.loop(); }
  bool isWriteBusy() const override { return app.isWriteBusy(); }
  size_t checkRecvFrame(uint8_t dest[]) override {
    size_t len = app.checkRecvFrame(dest);
    appCommand(cmd, dest, len);
    return len;
  }
  size_t writeFrame(const uint8_t src[], size_t len) override {
    size_t written = app.writeFrame(src, len);   // 0 if Bluetooth is off, disconnected or busy: logged all the same
    AppSend s;
    if (appReply(cmd, src, len, s)) sent(s);
    return written;
  }
  // An open MeshCore PR (#3897) adds a virtual writeReplyFrame (a reply goes only to the link that asked). Inherited,
  // its default would send to every link through writeFrame. Deleted here, it stops the build if the link gains it,
  // so that it gets forwarded (and its frames tapped) first.
  size_t writeReplyFrame(const uint8_t src[], size_t len) = delete;
};

// Logs an accepted app send: a new record, or the same message again (same conversation, sender timestamp and text:
// an app retry) updated in place, never losing an ACK. chan_conv: a channel message's conversation (convOfChannel);
// DMs take theirs from the key. node_name: ours, which the engine puts in front of channel text. NULL = not logged.
// now: our clock, for the record; ms: millis(), for the ACK it expects.
Msg* logAppSend(SentState& st, const AppSend& s, const uint8_t chan_conv[], const char* node_name, uint32_t now,
                uint32_t ms);
