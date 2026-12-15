#pragma once
// Which partition holds MeshCore's data. No Arduino here, so it is tested on the host (test/host).
//
// A partition labelled DATA_PARTITION ("meshcore") is always MeshCore's, wherever it sits in the table. With several
// SPIFFS partitions and none named, nothing is mounted: the old label-less mount took whichever came first, which
// under a launcher can be another app's.
//
// Without a named one, the default mode falls back to the only SPIFFS-subtype partition (default_8MB's "spiffs").
// That keeps standalone installs and existing nodes where they are: it is the partition the label-less mount used
// before, and no other SPIFFS partition can be hit by mistake. It does not show that the partition is MeshCore's:
// the subtype says nothing about who owns it or what it holds (under a launcher the only "spiffs" may be shared by
// every app, and LittleFS apps use the spiffs subtype too), and a mount only shows it holds a SPIFFS volume. Strict
// mode (DATA_PARTITION_STRICT) leaves that guess out: only the named partition is ever used.

#include <stdint.h>

#define DATA_SUBTYPE_SPIFFS 0x82

struct DataPartition { const char* label; uint8_t subtype; };   // data partitions, in table order

enum PickResult { PICK_NAMED, PICK_ONLY_SPIFFS, PICK_MISSING, PICK_AMBIGUOUS, PICK_NAMED_NOT_SPIFFS, PICK_NAMED_TWICE,
                  PICK_NAMED_MISSING };   // the last: strict mode, and no partition has the name
struct DataChoice { PickResult result; int index; };   // index into the list, -1 = mount nothing

DataChoice choosePartition(const DataPartition* parts, int count, const char* name, bool strict);
