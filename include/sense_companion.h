// SquachWatch -- HUMAN SENSING COMPANION MODE: the protocol and the settings.
//
// Companion mode is a second way to run HUMAN SENSING, beside the standard
// mode (one board, its own radio, the router's path). In companion mode the
// board listens for small helper boards running the companion firmware
// (companion/, flashed on plain ESP32s and Heltec LoRa 32s). Each helper
// scores the movement it sees and broadcasts a one-line report; the board
// turns the reports into a live heat map on a rough layout the user draws.
//
// The helpers talk to the board in one of two ways:
//   - ESP-NOW broadcast on one fixed channel (SENSE_COMP_CHANNEL), no WiFi
//     network needed. Discovery is automatic: every helper broadcasts its
//     report twice a second, and answers a $Q hello at once.
//   - When a WiFi network is saved (and every helper has joined it too), the
//     helpers also send the same report by UDP broadcast (SENSE_COMP_UDP_PORT)
//     and sense the router's traffic, which gives them more frames to score.
//     If that network cannot be joined, the board and the helpers fall back
//     to ESP-NOW by themselves. Companion mode never requires a network.
//
// Lines (ASCII, no newline required):
//   $C,<id>,<score>,<state>,<cal>,<rel>,<rssi>,<rate>   helper -> board
//     id    low 16 bits of the MAC, 4 hex digits (never 0000)
//     score 0-100 motion score       state  0-4 (SENSE_STATE_*)
//     cal   0-100 calibration        rel    0-100 trust
//     rssi  dBm                      rate   CSI readings a second
//   $Q,<id>   board -> helpers: "who is there?" (a helper answers at once)
//   $R,<id>   board -> helpers: recalibrate (keep the room still)
//   $B,<id>   board -> helpers: blink the status light (0000 = every helper)
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SENSE_COMP_UDP_PORT   42123
#define SENSE_COMP_CHANNEL    6        // the shared 2.4 GHz channel without a network
#define SENSE_COMP_MAX_NODES  16
#define SENSE_COMP_ONLINE_MS  10000    // a helper is online if heard this recently (tolerates lost reports)
#define SENSE_COMP_REPORT_MS  500      // a helper broadcasts its report this often
#define SENSE_COMP_HIST       60       // history kept per helper: one sample per ~0.5 s report (~30 s)
#define SENSE_COMP_HELLO_MS   2000     // the board asks "who is there?" this often

// The same room states as the standard engine (include/sense_cyd.h).
#define SENSE_STATE_CAL      0
#define SENSE_STATE_LOWDATA  1
#define SENSE_STATE_STILL    2
#define SENSE_STATE_POSSIBLE 3
#define SENSE_STATE_MOTION   4

// One helper, as the board last heard it.
struct SenseCompNode {
  uint16_t id;        // 1..FFFF
  uint8_t  score;     // 0-100
  uint8_t  state;     // SENSE_STATE_*
  uint8_t  cal;       // 0-100
  uint8_t  rel;       // 0-100
  int8_t   rssi;
  uint16_t rate;
  bool     online;    // filled in by senseCompNode(): heard within SENSE_COMP_ONLINE_MS
  uint32_t lastSeen;  // board millis()
};

static inline int senseCompFormatReport(char* b, size_t n, uint16_t id,
                                        uint8_t score, uint8_t state, uint8_t cal,
                                        uint8_t rel, int8_t rssi, uint16_t rate) {
  return snprintf(b, n, "$C,%04X,%u,%u,%u,%u,%d,%u",
                  (unsigned)(id & 0xFFFF), (unsigned)score, (unsigned)state,
                  (unsigned)cal, (unsigned)rel, (int)rssi, (unsigned)rate);
}

// True when `line` is a $C report; fills out (online/lastSeen are the caller's).
static inline bool senseCompParseReport(const char* line, SenseCompNode& out) {
  if (!line || line[0] != '$' || line[1] != 'C' || line[2] != ',') return false;
  const char* p = line + 3;
  char* end;
  const long id = strtol(p, &end, 16);
  if (end == p || *end != ',' || id <= 0 || id > 0xFFFF) return false;
  p = end + 1;
  long v[6]; int k = 0;
  while (k < 6) {
    v[k] = strtol(p, &end, 10);
    if (end == p) break;
    k++;
    if (*end != ',') break;
    p = end + 1;
  }
  if (k < 6) return false;
  out.id = (uint16_t)id;
  out.score = (uint8_t)(v[0] < 0 ? 0 : v[0] > 100 ? 100 : v[0]);
  out.state = (uint8_t)(v[1] < 0 ? 0 : v[1] > 4 ? 4 : v[1]);
  out.cal = (uint8_t)(v[2] < 0 ? 0 : v[2] > 100 ? 100 : v[2]);
  out.rel = (uint8_t)(v[3] < 0 ? 0 : v[3] > 100 ? 100 : v[3]);
  out.rssi = (int8_t)(v[4] < -127 ? -127 : v[4] > 0 ? 0 : v[4]);
  out.rate = (uint16_t)(v[5] < 0 ? 0 : v[5] > 60000 ? 60000 : v[5]);
  return true;
}

static inline int senseCompFormatHello(char* b, size_t n, uint16_t id) {
  return snprintf(b, n, "$Q,%04X", (unsigned)(id & 0xFFFF));
}
static inline int senseCompFormatRecal(char* b, size_t n, uint16_t id) {
  return snprintf(b, n, "$R,%04X", (unsigned)(id & 0xFFFF));
}
static inline int senseCompFormatBlink(char* b, size_t n, uint16_t id) {
  return snprintf(b, n, "$B,%04X", (unsigned)(id & 0xFFFF));
}
static inline bool senseCompIsHello(const char* line) {
  return line && line[0] == '$' && line[1] == 'Q';
}
static inline bool senseCompIsRecal(const char* line) {
  return line && line[0] == '$' && line[1] == 'R';
}
static inline bool senseCompIsBlink(const char* line) {
  return line && line[0] == '$' && line[1] == 'B';
}
// Fills the target id: 0000 means every helper.
static inline bool senseCompParseBlink(const char* line, uint16_t& id) {
  if (!line || line[0] != '$' || line[1] != 'B' || line[2] != ',') return false;
  const char* p = line + 3;
  char* end;
  const long v = strtol(p, &end, 16);
  if (end == p || v < 0 || v > 0xFFFF) return false;
  id = (uint16_t)v;
  return true;
}

#if defined(SENSE_CYD_APP)
// ---- Settings (src/sense_cyd/sense_companion_set.cpp): NVS, survives a restart ----
bool senseCompMode();                        // false = standard mode (default), true = companion
void senseCompSetMode(bool on);
// The rough layout: a marker's place on the map, 0..255 across and 0..255 down
// (0 = left/top). False when the user has not placed it yet. The same table
// holds helpers and the two fixed markers below.
#define SENSE_COMP_ID_CYD    0xFFFE   // the board itself on the map
#define SENSE_COMP_ID_ROUTER 0xFFFD   // the WiFi router (when the board is on a network)
bool senseCompPlace(uint16_t id, uint8_t& x, uint8_t& y);
void senseCompSetPlace(uint16_t id, uint8_t x, uint8_t y);

// ---- The board's companion engine (src/sense_cyd/sense_companion.cpp; faked in
// the PC emulator, sim/sense_cyd_sim.cpp) ----
bool     senseCompSupported();               // false on a board without its own 2.4 GHz radio
void     senseCompStart(const char* ssid, const char* pass);   // ssid "" = ESP-NOW only
void     senseCompStop();
void     senseCompTick();                    // every loop pass while running
bool     senseCompRunning();
void     senseCompCommand(const char* cmd);  // "cal" = recalibrate every helper
void     senseCompBlink(uint16_t id);        // blink one helper's status light (0000 = all)
uint8_t  senseCompNodeCount();               // helpers heard since the start
bool     senseCompNode(uint8_t i, SenseCompNode& out);         // i < count; fills online
// The board's own radio as read by companion mode: true while it senses on the
// shared channel. Fills score/state/cal/rel/rssi/rate; online is true.
bool     senseCompSelf(SenseCompNode& out);
uint8_t  senseCompSelfHistory(uint8_t* scoreOut, int8_t* rssiOut, uint8_t cap);
// The name of the WiFi network the board is joined to (the router's label).
bool     senseCompSsid(char* out, size_t cap);
// Helper i's own recent history, oldest sample first: motion score (0-100)
// and signal (dBm). Returns the number of samples written (<= cap).
uint8_t  senseCompNodeHistory(uint8_t i, uint8_t* scoreOut, int8_t* rssiOut, uint8_t cap);
uint8_t  senseCompLink();                    // 0 = ESP-NOW only, 1 = joined WiFi (UDP)
uint16_t senseCompChannel();                 // 2.4 GHz channel in use
#endif
