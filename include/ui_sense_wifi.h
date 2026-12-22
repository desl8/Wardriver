// SquachWatch-CYD -- the WiFi picker shown when HUMAN SENSING opens.
//
// It lists the saved networks first, then the networks the detector's raw
// scan can hear. Tapping a saved row opens sensing on that network; tapping
// a discovered row saves it (or asks for its password first, when locked)
// and opens sensing on it.
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>

class DetectionEngine;

enum class SenseWifiHit : uint8_t { NONE, ROW, RESCAN, BACK };

// Entry kinds in the list.
enum class SenseWifiKind : uint8_t { HEAD_SAVED, SAVED, HEAD_FOUND, FOUND };

void            uiSenseWifiInit(TFT_eSPI& t);
void            uiSenseWifiTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng);
SenseWifiHit    uiSenseWifiHit(TFT_eSPI& t, int x, int y, const DetectionEngine& eng, int* row);
SenseWifiKind   uiSenseWifiKind(int row);
const char*     uiSenseWifiSsid(int row);
bool            uiSenseWifiOpen(int row);
void            uiSenseWifiScrollBy(int delta);
void            uiSenseWifiSelect(int row);
int             uiSenseWifiSelected();
