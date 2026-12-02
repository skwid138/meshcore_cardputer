#pragma once
// Decisions that stop the data partition being wiped by accident. No Arduino here, so it is tested
// on the host (test/host).

#include <stddef.h>
#include <stdint.h>

// What a data partition that failed to mount actually holds. Only a fully read, all-0xFF partition counts as empty:
// a mount error alone is no proof that there is nothing to lose (another firmware's LittleFS, damaged SPIFFS, a
// partition shared under a launcher, a flash read error).
enum DataProbe { PROBE_ERASED, PROBE_LITTLEFS, PROBE_UNKNOWN, PROBE_READ_ERROR };

typedef bool (*ReadFlash)(uint32_t offset, uint8_t* dest, size_t len);
DataProbe probeData(ReadFlash read, uint32_t size);

// After a failed mount. found: there is a data partition at all.
bool formatNeedsOwner(bool found, DataProbe probe);              // show the format warning
bool shouldFormat(bool found, DataProbe probe, bool owner_agreed);
