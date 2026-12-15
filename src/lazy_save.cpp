#include "lazy_save.h"

// Times are millis() values, compared by their signed difference so that the wrap every 49.7 days doesn't matter:
// none is further than LAZY_MAX_MS or LAZY_RETRY_MS from now while it is in use.
static bool reached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

void lazyChanged(LazySave& s, uint32_t now) {
  if (!s.unsaved) {
    s.unsaved = true;
    s.latest = now + LAZY_MAX_MS;
  }
  if (s.failing) return;   // the retry time stands
  uint32_t quiet = now + LAZY_QUIET_MS;
  s.due = reached(quiet, s.latest) ? s.latest : quiet;
}

bool lazyDue(const LazySave& s, uint32_t now) { return s.unsaved && reached(now, s.due); }

void lazyAttempted(LazySave& s, uint32_t now, bool ok) {
  s.attempts++;
  if (ok) {
    s.completed++;
    s.unsaved = s.failing = false;
  } else {
    s.failed++;
    s.failing = true;
    s.due = now + LAZY_RETRY_MS;
  }
}
