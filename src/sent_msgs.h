#pragma once
// Our outgoing messages in the log: the ACKs our DMs wait for and the repeats of our latest channel message. No
// Arduino here, so it is tested on the host (test/host).

#include "msg_log.h"

// ---- outgoing records: DM ACKs and channel repeats

#define MAX_SENT_ACKS  16   // expected ACKs of recent DM attempts (each attempt has its own), oldest overwritten
#define ECHO_HASH_LEN  8    // MeshCore's MAX_HASH_SIZE: a packet hash, the same at every hop

// A message is known by its conversation, sender timestamp and text: one second can carry several messages. The text
// is kept as a hash, so two texts with the same hash, conversation and second can't be told apart: an ACK then marks
// both (accepted: about 2^-32 per such pair).
struct SentAck { uint32_t ack, sender_ts, text_hash; uint8_t conv[CONV_ID_LEN]; };
enum { ECHO_OFF, ECHO_WAIT_TX, ECHO_COUNT };

struct SentState {
  SentAck acks[MAX_SENT_ACKS];
  int ack_next;
  // our latest channel message, to count repeaters re-sending it (like the apps' "heard N repeats"): its packet hash
  // is taken when it is transmitted (echoTx), then received packets with that hash are its repeats
  uint8_t  echo;   // ECHO_*
  uint8_t  echo_hash[ECHO_HASH_LEN], echo_conv[CONV_ID_LEN];
  uint32_t echo_ts, echo_text_hash;
};

uint32_t msgTextHash(const Msg& m);
Msg* findSent(const uint8_t conv[], uint32_t sender_ts, uint32_t text_hash);   // newest outgoing record, or NULL
void expectAck(SentState& st, const Msg& m);     // a DM attempt went out: m.ack is the ACK it expects
bool ackRecv(SentState& st, uint32_t ack);       // true = one we expected: its message is ACKed (if still logged)
void echoArm(SentState& st, const Msg& m);       // a channel message was just queued to send
void echoTx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]);   // a channel packet we transmitted
void echoRx(SentState& st, const uint8_t hash[ECHO_HASH_LEN]);   // a channel packet we received
