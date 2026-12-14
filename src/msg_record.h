#pragma once
// A message record as msgsLoad() reads it back from /msgs. The firmware writes only valid records, but the file can
// be damaged (a bad or interrupted flash write) or written by other software, and the UI trusts two fields: the
// status indexes a table and the text is drawn as a C string. No Arduino here, so it is tested on the host
// (test/host).

#include "msg_log.h"

// Makes a record read from /msgs safe to use; a valid one keeps every byte but one: a retry in progress becomes
// ST_FAILED (retries don't survive a reboot). A damaged one has its text end at the record's last byte at the
// latest; a received one is always ST_RECV (it never shows as a send), and one we sent with an unknown status
// becomes ST_FAILED.
// False: drop it, its conversation is neither a DM nor a channel.
bool msgLoaded(Msg& m);
