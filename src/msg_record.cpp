#include "msg_record.h"

// The values of out a message we sent is written with: 1 typed here, 2 sent by the phone app through this device (the
// app-send logging). Every release reads any non-zero value as "sent by us".
#define OUT_LAST 2
// Repeats heard of a channel message of ours stop counting here (chat_client.cpp; the same in every release).
#define REPEATS_MAX 99

// A status this firmware can give a message we sent, in its conversation, once it is no longer being retried: sent,
// failed, or ACKed in a DM (a channel has no ACKs). A new status goes here and into ui_screens.cpp's STATUS[].
static bool sentStatusValid(const Msg& m) {
  return m.status == ST_SENT || m.status == ST_FAILED || (m.status == ST_ACKED && m.conv[0] == CONV_DM);
}

bool msgLoaded(Msg& m) {
  if (m.conv[0] != CONV_DM && m.conv[0] != CONV_CHANNEL) return false;
  m.text[sizeof(m.text) - 1] = 0;   // a valid text is shorter, so this byte is already 0
  if (!m.out) {
    m.status = ST_RECV;   // only our own messages have a send status (and no release writes another here)
    return true;
  }
  // Ours. A retry in progress (retries don't survive a reboot), a status it can't have here, or a direction byte no
  // release writes: nothing left says it was delivered.
  if (m.out > OUT_LAST || !sentStatusValid(m)) m.status = ST_FAILED;
  if (m.conv[0] == CONV_CHANNEL && m.attempt > REPEATS_MAX) m.attempt = 0;   // more repeats than are ever counted
  return true;
}
