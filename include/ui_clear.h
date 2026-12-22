// SquachWatch-CYD — "clear" (idle) screen
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "detection.h"

void uiClearInit(TFT_eSPI& t);
bool     uiMascotStep(uint32_t now, bool advance);
void     uiMascotStepSet(uint32_t ms);
uint32_t uiMascotStepMs();

void uiClearTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng,
                  bool advance = true, bool scanMenu = false);
// FOB MODE (StickS3): the main screen with no title bar and no buttons.
void uiClearSetFob(bool on);
// Cardputer ADV, EXT screen on: no scene, the counts and hotkeys instead.
void uiClearInfoOnly(bool on);

// The battery gauge: a lava lamp under the menu icon, filled to the charge.
// A board with a battery hands over a function that fills in the percent and
// whether it is on the cable, and returns false while no cell is plugged in.
// Boards without a battery never set one, and their screen does not change.
typedef bool (*BatterySource)(uint8_t& pct, bool& charging);
void uiClearSetBatterySource(BatterySource fn);
// The battery as the board reads it now; false on a board with no reading.
bool uiClearBatteryNow(uint8_t& pct, bool& charging);
bool uiClearHasBattery();   // a source is set: this board can show a battery

// TERMINAL MODE (Settings::boringMode()): the windows on the home screen.
// True while a gesture that started on a window is theirs.
bool uiTerminalTouch(int x, int y, bool valid, bool justDown, uint32_t now);
// Whether a TERMINAL MODE window is under (x, y): the menu's wide tap box
// gives way to it everywhere but on the menu glyph itself.
bool uiTerminalWindowAt(int x, int y);
// The device the terminal asked to open (its WATCH/HUNT/INFO/IGNORE menu), once.
bool uiTerminalTakeOpen(uint8_t mac[6]);
// The LOG's order without a tap (emulator shots): 0 TIME, 1 KIND, 2 DEVICE, 3 dBm;
// dir 1 is the first tap's order, -1 the flipped one.
void uiTerminalSetSort(uint8_t col, int8_t dir);
// The terminal's cursor stops for the boards without touch (StickS3, Cardputer).
// Boxes, so the cursor can light each one whole.
uint8_t uiTerminalStops(int16_t* rx, int16_t* ry, int16_t* rw, int16_t* rh, uint8_t cap);

// The watch/hunt indicator, bottom left of CLEAR. True when a tap landed on
// it; main.cpp opens the watch-alert screen, which is where the target is
// named and where REMOVE FROM WATCH LIST lives. Only ever true while a watch
// or a hunt is actually set -- the pill is not drawn otherwise.
bool uiClearWatchPillHit(int x, int y);
// The counter tiles under the screen: one per kind of thing in range right now,
// none when it is quiet. True if a tap landed on one, with the column's type
// (AIRTAG for the trackers, CAMERA for cameras and doorbells, HACKER for
// attack kit and evil twins); main.cpp opens the closest device in it.
bool uiClearCounterHit(int x, int y, DetectionType& column);
// Whether a device of type d is counted in that column.
bool uiClearColumnHolds(DetectionType column, DetectionType d);
// The tiles' centres, for the cursor on the boards with buttons.
uint8_t uiClearCounterStops(int16_t* xs, int16_t* ys, uint8_t cap);
// The NEARBY headline, drawn only with DETECTIONS set to CLASSIC and while
// something is live. Long-pressing it opens the closest device -- see
// main.cpp. False whenever it is not drawn.
bool uiClearNearbyHit(int x, int y);

// One XP counter tile, lit, at the main screen's scale: the FONTS page's
// preview of XP TILES. Returns its width.
int uiClearSampleTile(TFT_eSPI& t, int x, int y, const char* txt, uint16_t iconCol);
