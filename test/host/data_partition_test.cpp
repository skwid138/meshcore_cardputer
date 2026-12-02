// Host tests for src/data_partition.cpp (no Arduino, no hardware): ./test/host/run.sh
#include <stdio.h>
#include <string.h>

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

#define PICK(parts) choosePartition(parts, (int)(sizeof(parts) / sizeof(parts[0])), "meshcore", false)
#define PICK_STRICT(parts) choosePartition(parts, (int)(sizeof(parts) / sizeof(parts[0])), "meshcore", true)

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

  c = choosePartition(nullptr, 0, "meshcore", false);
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

  // the only SPIFFS partition's label must be its alone, compared whole: a longer one sharing its start is another
  const DataPartition near[] = { { "spiffs", SPIFFS }, { "spiffs_old", LITTLEFS } };
  c = PICK(near);
  CHECK(c.result == PICK_ONLY_SPIFFS && c.index == 0);
}

static void testStrictMode() {
  // the named partition is used exactly as in the default mode
  const DataPartition launcher[] = {
    { "nvs", NVS }, { "spiffs", SPIFFS }, { "meshcore", SPIFFS }, { "coredump", COREDUMP } };
  DataChoice c = PICK_STRICT(launcher);
  CHECK(c.result == PICK_NAMED && c.index == 2);

  // without it nothing is used, not even the only SPIFFS partition: it may be another app's
  const DataPartition default_8mb[] = {
    { "nvs", NVS }, { "otadata", 0x00 }, { "spiffs", SPIFFS }, { "coredump", COREDUMP } };
  c = PICK_STRICT(default_8mb);
  CHECK(c.result == PICK_NAMED_MISSING && c.index == -1);
  const DataPartition renamed[] = { { "nvs", NVS }, { "nodedata", SPIFFS } };
  c = PICK_STRICT(renamed);
  CHECK(c.result == PICK_NAMED_MISSING && c.index == -1);
  const DataPartition none[] = { { "nvs", NVS }, { "coredump", COREDUMP } };
  c = PICK_STRICT(none);
  CHECK(c.result == PICK_NAMED_MISSING && c.index == -1);
  c = choosePartition(nullptr, 0, "meshcore", true);
  CHECK(c.result == PICK_NAMED_MISSING && c.index == -1);

  // a named partition that can't be ours is refused as in the default mode
  const DataPartition wrong_type[] = { { "meshcore", LITTLEFS }, { "spiffs", SPIFFS } };
  c = PICK_STRICT(wrong_type);
  CHECK(c.result == PICK_NAMED_NOT_SPIFFS && c.index == -1);
  const DataPartition twice[] = { { "meshcore", SPIFFS }, { "meshcore", SPIFFS } };
  c = PICK_STRICT(twice);
  CHECK(c.result == PICK_NAMED_TWICE && c.index == -1);

  // another configured label, e.g. an existing layout's
  const DataPartition other[] = { { "nvs", NVS }, { "spiffs", SPIFFS }, { "nodedata", SPIFFS } };
  c = choosePartition(other, 3, "nodedata", true);
  CHECK(c.result == PICK_NAMED && c.index == 2);
  c = choosePartition(other, 3, "meshcore", true);
  CHECK(c.result == PICK_NAMED_MISSING && c.index == -1);
}

// SPIFFS.begin(), the format after a failed mount and SPIFFS.format() (factory reset) find the chosen partition again
// by its label: ESP-IDF takes the first data partition with that label, whatever its subtype (esp_spiffs_init(),
// v4.4.7). This is that rule.
static int labelTarget(const DataPartition* parts, int n, const char* label) {
  for (int i = 0; i < n; i++)
    if (strcmp(parts[i].label, label) == 0) return i;
  return -1;
}

static void testFallbackLabelShared() {
  // the only SPIFFS partition shares its label with a LittleFS one earlier in the table: mounting and formatting by
  // that label would hit the LittleFS one
  const DataPartition before[] = { { "nvs", NVS }, { "spiffs", LITTLEFS }, { "spiffs", SPIFFS } };
  DataChoice c = PICK(before);
  CHECK(c.result == PICK_AMBIGUOUS && c.index == -1);
  const DataPartition after[] = { { "spiffs", SPIFFS }, { "spiffs", COREDUMP } };   // a broken table either way
  c = PICK(after);
  CHECK(c.result == PICK_AMBIGUOUS && c.index == -1);
}

// Every table of up to 4 data partitions over a few labels and subtypes, in both modes: the choice matches the rules,
// is a SPIFFS partition, and is the one its label leads back to, so mount and format can't land elsewhere.
static void testEveryTable() {
  const char* labels[] = { "meshcore", "spiffs", "other" };
  const uint8_t subtypes[] = { SPIFFS, LITTLEFS, NVS };
  DataPartition t[4];
  int chosen = 0, refused = 0;
  for (int n = 0; n <= 4; n++) {
    int tables = 1;
    for (int i = 0; i < n; i++) tables *= 9;
    for (int k = 0; k < tables; k++) {
      for (int i = 0, v = k; i < n; i++, v /= 9) t[i] = { labels[v % 9 / 3], subtypes[v % 3] };
      int named = 0, named_at = -1, spiffs = 0, spiffs_at = -1;
      for (int i = 0; i < n; i++) {
        if (strcmp(t[i].label, "meshcore") == 0) { named++; named_at = i; }
        if (t[i].subtype == SPIFFS) { spiffs++; spiffs_at = i; }
      }
      for (int strict = 0; strict <= 1; strict++) {
        int expect = -1;
        if (named == 1 && t[named_at].subtype == SPIFFS) expect = named_at;
        else if (!strict && named == 0 && spiffs == 1) {
          int same_label = 0;
          for (int i = 0; i < n; i++) same_label += strcmp(t[i].label, t[spiffs_at].label) == 0;
          if (same_label == 1) expect = spiffs_at;
        }
        DataChoice c = choosePartition(t, n, "meshcore", strict);
        if (c.index != expect) {
          printf("  table %d/%d strict=%d: chose %d, expected %d\n", n, k, strict, c.index, expect);
          failures++;
          continue;
        }
        if (c.index < 0) { refused++; continue; }
        chosen++;
        CHECK(t[c.index].subtype == SPIFFS);
        CHECK(labelTarget(t, n, t[c.index].label) == c.index);
      }
    }
  }
  CHECK(chosen > 0 && refused > 0);
}

int main() {
  testNamedPartitionWins();
  testNamedButUnusable();
  testStandaloneLayouts();
  testAmbiguousRefused();
  testMissing();
  testLabelCompare();
  testStrictMode();
  testFallbackLabelShared();
  testEveryTable();
  if (failures) {
    printf("%d check(s) failed\n", failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
