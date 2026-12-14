#include "msg_record.h"

// The last status any release writes: a new one goes here and into ui_screens.cpp's STATUS[] (one entry each).
#define ST_LAST ST_FAILED

bool msgLoaded(Msg& m) {
  if (m.conv[0] != CONV_DM && m.conv[0] != CONV_CHANNEL) return false;
  m.text[sizeof(m.text) - 1] = 0;   // a valid text is shorter, so this byte is already 0
  if (!m.out) m.status = ST_RECV;   // only our own messages have a send status (and no release writes another here)
  else if (m.status == ST_SENDING) m.status = ST_FAILED;   // retries don't survive a reboot
  else if (m.status > ST_LAST) m.status = ST_FAILED;
  return true;
}
