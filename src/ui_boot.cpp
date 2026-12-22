// SquachWatch-CYD — boot splash implementation
//
// A plain black screen: "larpOS" in white, with the splat logo floating
// gently beneath it. Nothing else is drawn here; main.cpp still overlays
// the crash card on top if the last boot died.
#include "ui_boot.h"
#include "splat_logo.h"
#include <math.h>

void uiBootInit(TFT_eSPI& t) {
    t.fillRect(0, 0, t.width(), t.height(), 0x0000);
}

void uiBootTick(TFT_eSPI& t, uint32_t now) {
    const int w = t.width();
    const int h = t.height();

    // Clear to black every frame: the logo bobs, so its old position has
    // to be erased.
    t.fillRect(0, 0, w, h, 0x0000);

    // Built-in font: "larpOS" has lowercase letters, which the Bangers
    // headline font does not cover.
    const int ts = (w >= 400) ? 6 : 4;              // text scale
    const int textH = 8 * ts;                       // built-in font line height
    const int gap = 14;
    const int total = textH + gap + SPLAT_LOGO_H;
    const int top = (h - total) / 2 - 6;            // a little room for the bob

    t.setTextSize(ts);
    t.setTextColor(0xFFFF);
    const char* title = "larpOS";
    const int tw = t.textWidth(title);
    t.setCursor((w - tw) / 2, top);
    t.print(title);
    t.setTextSize(1);

    // Gentle up-and-down float, about +/-4 px on a 2.4s period.
    const int bob = (int)(sinf((float)now * 0.0026f) * 4.0f);
    const int lx = (w - SPLAT_LOGO_W) / 2;
    const int ly = top + textH + gap + bob;
    for (int j = 0; j < SPLAT_LOGO_H; j++) {
        const uint16_t* row = &SPLAT_LOGO[j * SPLAT_LOGO_W];
        const int y = ly + j;
        if (y < 0 || y >= h) continue;
        for (int i = 0; i < SPLAT_LOGO_W; i++) {
            const int x = lx + i;
            if (x < 0 || x >= w) continue;
            t.drawPixel(x, y, row[i]);
        }
    }
}

bool uiBootDone(uint32_t startMs, uint32_t holdMs) {
    return (millis() - startMs) >= holdMs;
}
