// Host tests for src/data_partition.cpp (no Arduino, no hardware): ./test/host/run.sh
#include <stdio.h>

#include "../../src/data_partition.h"

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                  \
    }                                                              \
  } while (0)

#define SPIFFS   DATA_SUBTYPE_SPIFFS
#define LITTLEFS 0x83
#define NVS      0x02
#define COREDUMP 0x03

#define PICK(parts) choosePartition(parts, (int)(sizeof(parts) / sizeof(parts[0])), "meshcore")

static void testNamedPartitionWins() {
  // the named one is used wherever it sits, even after another app's spiffs
  const DataPartition launcher[] = {
    { "nvs", NVS }, { "spiffs", SPIFFS }, { "meshcore", SPIFFS }, { "coredump", COREDUMP } };
  DataChoice c = PICK(launcher);
  CHECK(c.result == PICK_NAMED && c.index == 2);

  const DataPartition alone[] = { { "nvs", NVS }, { "meshcore", SPIFFS } };
  c = PICK(alone);
  CHECK(c.result == PICK_NAMED && c.index == 1);
}

static void testNamedButUnusable() {
  // never fall back to another partition when the named one exists but can't be ours
  const DataPartition wrong_type[] = { { "meshcore", LITTLEFS }, { "spiffs", SPIFFS } };
  DataChoice c = PICK(wrong_type);
  CHECK(c.result == PICK_NAMED_NOT_SPIFFS && c.index == -1);

  const DataPartition twice[] = { { "meshcore", SPIFFS }, { "meshcore", SPIFFS } };
  c = PICK(twice);
  CHECK(c.result == PICK_NAMED_TWICE && c.index == -1);
}

static void testStandaloneLayouts() {
  // arduino default_8MB.csv, as flashed by the release image and the web installer: unchanged behaviour
  const DataPartition default_8mb[] = {
    { "nvs", NVS }, { "otadata", 0x00 }, { "spiffs", SPIFFS }, { "coredump", COREDUMP } };
  DataChoice c = PICK(default_8mb);
  CHECK(c.result == PICK_ONLY_SPIFFS && c.index == 2);

  // a single data partition under any other label (e.g. renamed in a launcher) is still the only candidate
  const DataPartition renamed[] = { { "nvs", NVS }, { "nodedata", SPIFFS } };
  c = PICK(renamed);
  CHECK(c.result == PICK_ONLY_SPIFFS && c.index == 1);
}

static void testAmbiguousRefused() {
  // two candidates and none named: the old behaviour mounted (and formatted) whichever came first
  const DataPartition two[] = { { "nodedata", SPIFFS }, { "spiffs", SPIFFS } };
  DataChoice c = PICK(two);
  CHECK(c.result == PICK_AMBIGUOUS && c.index == -1);

  const DataPartition two_plus_lfs[] = { { "spiffs", LITTLEFS }, { "a", SPIFFS }, { "b", SPIFFS } };
  c = PICK(two_plus_lfs);
  CHECK(c.result == PICK_AMBIGUOUS && c.index == -1);
}

static void testMissing() {
  const DataPartition none[] = { { "nvs", NVS }, { "coredump", COREDUMP } };
  DataChoice c = PICK(none);
  CHECK(c.result == PICK_MISSING && c.index == -1);

  const DataPartition only_lfs[] = { { "nvs", NVS }, { "spiffs", LITTLEFS } };   // LittleFS subtype: not ours
  c = PICK(only_lfs);
  CHECK(c.result == PICK_MISSING && c.index == -1);

  c = choosePartition(nullptr, 0, "meshcore");
  CHECK(c.result == PICK_MISSING && c.index == -1);
}

static void testLabelCompare() {
  // labels are compared exactly (up to the table's 16 bytes)
  const DataPartition similar[] = { { "meshcore2", SPIFFS }, { "MeshCore", SPIFFS } };
  DataChoice c = PICK(similar);
  CHECK(c.result == PICK_AMBIGUOUS);

  const DataPartition prefix[] = { { "meshcor", SPIFFS } };
  c = PICK(prefix);
  CHECK(c.result == PICK_ONLY_SPIFFS && c.index == 0);
}

int main() {
  testNamedPartitionWins();
  testNamedButUnusable();
  testStandaloneLayouts();
  testAmbiguousRefused();
  testMissing();
  testLabelCompare();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
