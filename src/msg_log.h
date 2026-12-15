#pragma once
// The message log (/msgs): one list for all conversations; when full, the busiest conversation loses its oldest.
// store.cpp keeps it and saves it lazily. No Arduino here, so code that writes it is tested on the host (test/host).

#include <stddef.h>
#include <stdint.h>

#define MSG_LOG_SIZE  96
#define MSG_TEXT_LEN  160     // MeshCore's MAX_TEXT_LEN (store.h checks they agree)
#define CONV_ID_LEN   7       // [0] = CONV_*, [1..6] = contact pubkey prefix / channel secret prefix
enum { CONV_CHANNEL = 1, CONV_DM = 2 };
enum { ST_RECV = 0, ST_SENDING, ST_SENT, ST_ACKED, ST_FAILED };
enum { OUT_DEVICE = 1, OUT_APP = 2 };   // Msg.out of a message we sent: typed here / sent by the phone app through us

struct Msg {
  uint32_t ts;          // our clock, for display
  uint32_t sender_ts;   // timestamp in the packet (kept across DM retries)
  uint32_t ack;         // expected ACK crc (outgoing DM)
  uint32_t deadline;    // millis() when the current DM attempt times out
  uint8_t  conv[CONV_ID_LEN];
  uint8_t  out;         // 0 = received, else sent by us: OUT_DEVICE or OUT_APP (v0.5.0 and older read it as a bool)
  uint8_t  status;      // ST_*
  uint8_t  attempt;      // outgoing DM: retry number. Outgoing channel msg: repeaters heard re-sending it
  uint8_t  unread;
  char     text[MSG_TEXT_LEN + 1];   // channel msgs keep MeshCore's "sender: text" form
};

// /msgs is these records, raw, with no header: the layout is frozen (every release since v0.2.0 reads these bytes).
static_assert(sizeof(Msg) == 188 && offsetof(Msg, sender_ts) == 4 && offsetof(Msg, ack) == 8 &&
              offsetof(Msg, deadline) == 12 && offsetof(Msg, conv) == 16 && offsetof(Msg, out) == 23 &&
              offsetof(Msg, status) == 24 && offsetof(Msg, attempt) == 25 && offsetof(Msg, unread) == 26 &&
              offsetof(Msg, text) == 27 && sizeof(((Msg*)0)->text) == 161,
              "Msg's layout is frozen: a new layout goes to a new file");

extern uint32_t msg_seq;    // bumps on any message change (UI redraws)
extern uint32_t msg_added;  // bumps on every new message (UI notifies)
int  msgCount();
Msg* msgAt(int i);          // 0 = oldest
Msg* msgAdd();              // evicts when full
void msgsDeleteConv(const uint8_t conv[]);
void msgsChanged();         // schedule a lazy save
void msgsLoad();
