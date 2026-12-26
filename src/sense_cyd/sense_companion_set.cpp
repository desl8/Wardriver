// SquachWatch -- HUMAN SENSING COMPANION MODE: the settings that survive a restart.
// See include/sense_companion.h.
//
// The mode (standard or companion) and the rough layout the user draws go to
// NVS under their own namespace, apart from SETTINGS. A missing key means the
// default: standard mode, and no helper placed yet.
#if defined(SENSE_CYD_APP)
#include <Preferences.h>
#include "sense_companion.h"

namespace {
Preferences& prefs() {
  static Preferences p;
  static bool open = false;
  if (!open) { open = p.begin("senseComp", false); }
  return p;
}

struct Place { uint16_t id; uint8_t x, y; };   // 4 bytes each: the blob is portable
static const uint8_t PLACE_CAP = 24;           // remembered places (more than the node table)

void loadPlaces(Place* out, uint8_t& n) {
  n = 0;
  if (!prefs().isKey("place")) return;
  const size_t len = prefs().getBytesLength("place");
  if (!len || len > sizeof(Place) * PLACE_CAP) return;
  prefs().getBytes("place", out, len);
  n = (uint8_t)(len / sizeof(Place));
  if (n > PLACE_CAP) n = PLACE_CAP;
}
}  // namespace

bool senseCompMode() { return prefs().getBool("mode", false); }
void senseCompSetMode(bool on) { prefs().putBool("mode", on); }

bool senseCompPlace(uint16_t id, uint8_t& x, uint8_t& y) {
  Place list[PLACE_CAP]; uint8_t n = 0;
  loadPlaces(list, n);
  for (uint8_t i = 0; i < n; i++) if (list[i].id == id) { x = list[i].x; y = list[i].y; return true; }
  return false;
}

void senseCompSetPlace(uint16_t id, uint8_t x, uint8_t y) {
  Place list[PLACE_CAP]; uint8_t n = 0;
  loadPlaces(list, n);
  int at = -1;
  for (uint8_t i = 0; i < n; i++) if (list[i].id == id) { at = i; break; }
  if (at < 0) {
    if (n < PLACE_CAP) at = n++;
    else { at = 0; }   // full: overwrite the first (helpers come and go rarely)
  }
  list[at].id = id; list[at].x = x; list[at].y = y;
  prefs().putBytes("place", list, (size_t)n * sizeof(Place));
}
#endif
