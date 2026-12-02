#pragma once
// Which partition holds MeshCore's data. No Arduino here, so it is tested on the host (test/host).
//
// A partition labelled DATA_PARTITION ("meshcore") is always MeshCore's, wherever it sits in the table. Without one,
// the only SPIFFS-subtype partition is used, as before (default_8MB's "spiffs"). With several and none named, nothing
// is mounted: the old label-less mount took whichever came first, which under a launcher can be another app's.

#include <stdint.h>

#define DATA_SUBTYPE_SPIFFS 0x82

struct DataPartition { const char* label; uint8_t subtype; };   // data partitions, in table order

enum PickResult { PICK_NAMED, PICK_ONLY_SPIFFS, PICK_MISSING, PICK_AMBIGUOUS, PICK_NAMED_NOT_SPIFFS, PICK_NAMED_TWICE };
struct DataChoice { PickResult result; int index; };   // index into the list, -1 = mount nothing

DataChoice choosePartition(const DataPartition* parts, int count, const char* name);
