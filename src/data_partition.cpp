#include <string.h>
#include "data_partition.h"

DataChoice choosePartition(const DataPartition* parts, int count, const char* name, bool strict) {
  int named = -1, named_count = 0, spiffs = -1, spiffs_count = 0;
  for (int i = 0; i < count; i++) {
    if (strncmp(parts[i].label, name, 16) == 0) {
      named = i;
      named_count++;
    }
    if (parts[i].subtype == DATA_SUBTYPE_SPIFFS) {
      spiffs = i;
      spiffs_count++;
    }
  }
  // a named partition is ours, or nothing is: never fall back past it
  if (named_count > 1) return { PICK_NAMED_TWICE, -1 };
  if (named_count == 1) {
    if (parts[named].subtype != DATA_SUBTYPE_SPIFFS) return { PICK_NAMED_NOT_SPIFFS, -1 };
    return { PICK_NAMED, named };
  }
  if (strict) return { PICK_NAMED_MISSING, -1 };   // never anyone else's storage
  if (spiffs_count != 1) return { spiffs_count == 0 ? PICK_MISSING : PICK_AMBIGUOUS, -1 };
  // mount and format find it again by label, taking the first data partition with it: the label must be its alone
  for (int i = 0; i < count; i++)
    if (i != spiffs && strncmp(parts[i].label, parts[spiffs].label, 16) == 0) return { PICK_AMBIGUOUS, -1 };
  return { PICK_ONLY_SPIFFS, spiffs };
}
