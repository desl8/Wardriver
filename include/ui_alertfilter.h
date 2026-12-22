// SquachWatch-CYD — ALERT FILTER screen. Opened from Settings' ALERT FILTER
// row. Three preset rows (ALL, MED+, HIGH ONLY) followed by one checkbox row
// per device category. Presets set the confidence floor and switch every
// category back on; category rows toggle whether that type may open ALERT.
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "state.h"

class DetectionEngine;

void uiAlertFilterInit(TFT_eSPI& t);
void uiAlertFilterTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng);
void uiAlertFilterScroll(int delta);   // positive = scroll down

// Row index under (x,y): 0..2 = presets, 3.. = catalogueAt(row - 3).
// Returns -1 when the point is outside every row.
int uiAlertFilterHitTest(TFT_eSPI& t, int x, int y, int screenW, int screenH);
