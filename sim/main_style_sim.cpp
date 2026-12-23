// Small render harness for checking the Settings menus, colour themes and UI
// styles. It compiles the firmware's own ui_settings.cpp / theme.cpp against
// the emulator shims and writes one PNG.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <TFT_eSPI.h>
#include <Arduino.h>
#include "theme.h"
#include "settings.h"
#include "clock.h"
#include "regulars.h"
#include "detection.h"
#include "ui_settings.h"
#include "ui_detfilter.h"
#include "png_writer.h"

namespace Mesh {
TxStatus txStatus() { TxStatus s{}; return s; }
void radioTick(uint32_t) {}
}

static std::vector<uint8_t> toRgb888(const std::vector<uint16_t>& src) {
    std::vector<uint8_t> out;
    out.reserve(src.size() * 3);
    for (uint16_t v : src) {
        uint8_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
        out.push_back((uint8_t)((r << 3) | (r >> 2)));
        out.push_back((uint8_t)((g << 2) | (g >> 4)));
        out.push_back((uint8_t)((b << 3) | (b >> 2)));
    }
    return out;
}

int main(int argc, char** argv) {
    bool portrait = false;
    int themeIdx = 0, styleIdx = 0, page = 0, scrollBy = 0, frames = 24;
    std::string outPath = "style.png", sizeArg, screen = "settings";
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--portrait") portrait = true;
        else if (a == "--theme" && i + 1 < argc) themeIdx = atoi(argv[++i]);
        else if (a == "--style" && i + 1 < argc) styleIdx = atoi(argv[++i]);
        else if (a == "--page" && i + 1 < argc) page = atoi(argv[++i]);
        else if (a == "--scroll" && i + 1 < argc) scrollBy = atoi(argv[++i]);
        else if (a == "--frames" && i + 1 < argc) frames = atoi(argv[++i]);
        else if (a == "--size" && i + 1 < argc) sizeArg = argv[++i];
        else if (a == "--out" && i + 1 < argc) outPath = argv[++i];
        else if (a == "--screen" && i + 1 < argc) screen = argv[++i];
    }
    int W = portrait ? 240 : 320;
    int H = portrait ? 320 : 240;
    if (!sizeArg.empty()) {
        int sw = 0, sh = 0;
        if (sscanf(sizeArg.c_str(), "%dx%d", &sw, &sh) == 2 && sw > 63 && sh > 63) {
            W = sw; H = sh;
            Theme::setCompact(H < 200);
            Theme::setLarge((W < H ? W : H) >= 320);
        }
    }

    TFT_eSPI tft(W, H);
    tft.init();
    tft.setRotation(portrait ? 0 : 1);
    TFT_eSprite frame(&tft);
    frame.setColorDepth(8);
    frame.createSprite(W, H);

    Settings::load();
    Clock::begin();
    Regulars::begin();
    Settings::setPalette((uint8_t)(themeIdx % Theme::PALETTE_COUNT));
    Settings::setStyle((uint8_t)(styleIdx % Theme::STYLE_COUNT));

    DetectionEngine engine;
    engine.init();

    if (screen == "detfilter") {
        uiDetFilterInit(frame);
        for (int i = 0; i < scrollBy; i++) uiDetFilterScroll(1);
    } else {
        uiSettingsInit(frame);
        if (page > 0) uiSettingsOpenPage((SettingsPage)page);
        for (int i = 0; i < scrollBy; i++) uiSettingsScroll(1);
    }

    uint32_t now = 1000;
    for (int f = 0; f < frames; f++) {
        SimClock::virtualTime = true;
        SimClock::nowMs = now;
        if (screen == "detfilter") uiDetFilterTick(frame, now, engine);
        else uiSettingsTick(frame, now, engine);
        now += 33;
    }
    frame.pushSprite(0, 0);
    std::vector<uint8_t> rgb = toRgb888(tft.pixelsRGB565());
    if (!PngWriter::write(outPath.c_str(), W, H, rgb.data())) {
        fprintf(stderr, "failed to write %s\n", outPath.c_str());
        return 1;
    }
    printf("rendered -> %s (%dx%d, theme %d, style %d, page %d)\n",
           outPath.c_str(), W, H, themeIdx, styleIdx, page);
    return 0;
}
