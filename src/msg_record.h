#pragma once
// A message record as msgsLoad() reads it back from /msgs. The firmware writes only valid records, but the file can
// be damaged (a bad or interrupted flash write) or written by other software, and the UI trusts two fields: the
// status indexes a table and the text is drawn as a C string. No Arduino here, so it is tested on the host
// (test/host).

#include "msg_log.h"

// Makes a record read from /msgs safe to use; a valid one keeps every byte but one: a retry in progress becomes
// ST_FAILED (retries don't survive a reboot). A damaged one has its text end at the record's last byte at the
// latest, and:
// - received (out 0): always ST_RECV, so it never shows as a send;
// - sent by us (any other out, as every release reads it; out itself is kept): it shows as delivered or heard only
//   if this firmware can have marked it so. It keeps ST_SENT, ST_FAILED, or ST_ACKED in a DM, and only with an out
//   that is written (1 typed here, 2 sent by the phone app); anything else becomes ST_FAILED. A channel message's
//   repeat count over 99 (never counted) becomes 0.
// False: drop it, its conversation is neither a DM nor a channel.
bool msgLoaded(Msg& m);
