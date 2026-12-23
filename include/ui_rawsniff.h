// SquachWatch-CYD — raw WiFi packet sniffer screen (Wireshark-style)
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>
#include "detection.h"

enum class RawSniffTap : uint8_t { NONE, BACK, CLEAR, SORT, FILTER };

void uiRawSniffInit(TFT_eSPI& t);
void uiRawSniffTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng,
                    bool filterOpen = false);
void uiRawSniffScroll(int delta);      // positive = scroll down (older)
bool uiRawSniffDetail();               // true while a packet's bytes are open
void uiRawSniffCloseDetail();
// A tap at (x,y): opens a packet row in the list, or returns BACK/CLEAR/SORT/
// FILTER for the bars. Dragging is handled by uiRawSniffScroll() or the
// scrollbar's drag functions.
RawSniffTap uiRawSniffTap(TFT_eSPI& t, const DetectionEngine& eng,
                          int x, int y, int screenW, int screenH);

// ---- sort / filter ---------------------------------------------------------
void uiRawSniffCycleSort();
const char* uiRawSniffSortName();
const char* uiRawSniffFilterName();

// ---- filter panel (modal, opened from the FILTER half of the strip) --------
const int UI_RAWSNIFF_FILTER_N = 6;
bool uiRawSniffFilterPanelHit(TFT_eSPI& t, int x, int y, int screenW, int screenH);
int  uiRawSniffFilterHit(TFT_eSPI& t, int x, int y, int screenW, int screenH);
void uiRawSniffFilterScroll(int delta);
void uiRawSniffFilterSelectIndex(int option);

// ---- wide, draggable scrollbar on the list ---------------------------------
bool uiRawSniffScrollbarHit(TFT_eSPI& t, int x, int y, int screenW, int screenH,
                            const DetectionEngine& eng);
void uiRawSniffScrollbarDrag(TFT_eSPI& t, int y, int screenW, int screenH,
                             const DetectionEngine& eng);
