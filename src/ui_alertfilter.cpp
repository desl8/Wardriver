// SquachWatch-CYD — ALERT FILTER screen implementation
#include "ui_alertfilter.h"
#include "ui_scroll.h"
#include "theme.h"
#include "settings.h"
#include <Arduino.h>

static const int TOP_MARGIN = 32;
static const uint8_t PRESET_ROWS = 3;
static int g_scroll = 0;

static uint8_t rowCount() { return (uint8_t)(PRESET_ROWS + CATALOGUE_N); }
static bool isPresetRow(uint8_t i) { return i < PRESET_ROWS; }
static DetectionType rowType(uint8_t i) { return catalogueAt((uint8_t)(i - PRESET_ROWS)); }

static void computeGeom(TFT_eSPI& t, int screenH, int& top, int& bodyBottom, int& rowH) {
    top = TOP_MARGIN + Theme::listHeadingH();
    bodyBottom = screenH - Theme::pinnedBackH(t.width()) - 2;
    t.setTextSize(Theme::uiMenuTextSize(t));
    rowH = t.fontHeight() + Theme::listRowPad();
}

void uiAlertFilterInit(TFT_eSPI& t) {
    g_scroll = 0;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

void uiAlertFilterScroll(int delta) {
    g_scroll += delta;
    if (g_scroll < 0) g_scroll = 0;
}

static const char* presetLabel(uint8_t p) {
    switch (p) {
        case 0:  return "ALL";
        case 1:  return "MED+";
        default: return "HIGH ONLY";
    }
}

static void drawPresetRow(TFT_eSPI& t, int w, int y, int hgt, uint8_t p) {
    const bool allTypes = Settings::alertEnabledTypeCount() == CATALOGUE_N;
    const bool on = allTypes && (uint8_t)Settings::minConfidence() == p;
    Theme::drawListRowPanel(t, w, y, hgt);
    Theme::menuFontOn(t, false);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(8, y + (hgt - t.fontHeight()) / 2);
    t.print(presetLabel(p));

    const char* value = on ? "ON" : "OFF";
    t.setTextColor(on ? Theme::WHITE : Theme::RED, Theme::BG);
    int vw = t.textWidth(value);
    t.setCursor(w - 18 - vw, y + (hgt - t.fontHeight()) / 2);
    t.print(value);
    t.setTextFont(1);
}

static void drawTypeRow(TFT_eSPI& t, int w, int y, int hgt, DetectionType type) {
    const bool on = Settings::alertTypeEnabled(type);
    Theme::drawListRowPanel(t, w, y, hgt);
    Theme::menuFontOn(t, false);
    t.setTextColor(Theme::AMBER, Theme::BG);
    t.setCursor(8, y + (hgt - t.fontHeight()) / 2);
    t.print(detectionTypeName(type));

    const char* value = on ? "ON" : "OFF";
    t.setTextColor(on ? Theme::WHITE : Theme::RED, Theme::BG);
    int vw = t.textWidth(value);
    t.setCursor(w - 18 - vw, y + (hgt - t.fontHeight()) / 2);
    t.print(value);
    t.setTextFont(1);
}

static void drawRow(TFT_eSPI& t, int w, int y, int hgt, uint8_t i) {
    if (isPresetRow(i)) drawPresetRow(t, w, y, hgt, i);
    else                drawTypeRow(t, w, y, hgt, rowType(i));
}

void uiAlertFilterTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng) {
    int w = t.width(), h = t.height();

    int top, bodyBottom, rowH;
    computeGeom(t, h, top, bodyBottom, rowH);

    Theme::Palette saved = Theme::dimPaletteForOverlay(179);
    const int bgTop = 0;
    if (!Theme::stillBackdrop(t)) switch (Settings::background()) {
        case Settings::Background::STARFIELD: Theme::drawStarfield(t, now, bgTop, bodyBottom); break;
        case Settings::Background::TOASTERS:   Theme::drawFlyingToasters(t, now, bgTop, bodyBottom); break;
        case Settings::Background::AQUARIUM:   Theme::drawAquarium(t, now, bgTop, bodyBottom); break;
        case Settings::Background::TERMINAL:   Theme::drawTerminalLog(t, now, bgTop, bodyBottom); break;
        case Settings::Background::FIREFLIES:  Theme::drawFireflies(t, now, bgTop, bodyBottom); break;
        case Settings::Background::FIRE:       Theme::drawFire(t, now, bgTop, bodyBottom); break;
        case Settings::Background::SNOWFALL:   Theme::drawSnowfall(t, now, bgTop, bodyBottom); break;
        case Settings::Background::SPECTRUM:   Theme::drawGibson(t, now, bgTop, bodyBottom, eng); break;
        case Settings::Background::SYNTHWAVE:  Theme::drawSynthwave(t, now, bgTop, bodyBottom); break;
        case Settings::Background::ALLEY:      Theme::drawAlley(t, now, bgTop, bodyBottom); break;
        case Settings::Background::BLACK:      t.fillRect(0, bgTop, t.width(), bodyBottom - bgTop, Theme::BG); break;
        default:                               Theme::drawDigitalRain(t, now, bgTop, bodyBottom, true); break;
    }
    Theme::restorePalette(saved);

    Theme::drawTitleBar(t, ">> ALERT FILTER <<");
    Theme::drawListHeading(t, "ALERT LEVEL", Theme::AMBER);

    uint8_t n = rowCount();
    uiClampScroll(g_scroll, n, bodyBottom - top, rowH);
    int y = top;
    int idx = g_scroll;
    int visibleCount = 0;
    while (idx < n) {
        if (y + rowH > bodyBottom) break;
        drawRow(t, w, y, rowH, (uint8_t)idx);
        y += rowH;
        idx++;
        visibleCount++;
    }

    Theme::drawScrollbar(t, w - 4, top, bodyBottom - top, n, visibleCount, g_scroll);
    Theme::drawPinnedBack(t, "[ BACK ]");
}

int uiAlertFilterHitTest(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    (void)x;
    (void)screenW;
    int top, bodyBottom, rowH;
    computeGeom(t, screenH, top, bodyBottom, rowH);

    uint8_t n = rowCount();
    uiClampScroll(g_scroll, n, bodyBottom - top, rowH);
    int cy = top;
    int idx = g_scroll;
    while (idx < n) {
        if (cy + rowH > bodyBottom) break;
        if (y >= cy && y < cy + rowH) return idx;
        cy += rowH;
        idx++;
    }
    return -1;
}
