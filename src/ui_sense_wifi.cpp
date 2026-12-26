// SquachWatch-CYD -- the WiFi picker for HUMAN SENSING. See include/ui_sense_wifi.h.
#include "ui_sense_wifi.h"
#include "ota_wifi.h"
#include "detection.h"
#include "theme.h"
#include <Arduino.h>
#include <stdio.h>
#include <string.h>

namespace {

const int ROW_Y0  = 34;
const int ROW_GAP = 2;
const int MAX_ENTRIES = 40;
const int MAX_FOUND   = 24;

int btnH() { return Theme::dialogBtnH(28); }
int rowH() { return Theme::large() ? 38 : 24; }
int headH() { return Theme::large() ? 22 : 16; }

struct Entry {
    SenseWifiKind kind;
    char ssid[33];
    bool open;
};

Entry s_ent[MAX_ENTRIES];
int   s_n = 0;
int   s_scroll = 0;
int   s_selected = -1;

bool in(int x, int y, int bx, int by, int bw, int bh) {
    const int slop = 6;
    return x >= bx - slop && x < bx + bw + slop && y >= by - slop && y < by + bh + slop;
}

// Two buttons side by side (RESCAN, BACK), or stacked on a very narrow panel.
struct Bar { int rows, w, x[2], y[2]; };
Bar bar(TFT_eSPI& t) {
    Bar b;
    const int gap = 8;
    b.rows = 1;
    b.w = (t.width() - 16 - gap) / 2;
    if (b.w > 140) b.w = 140;
    const int span = 2 * b.w + gap;
    for (int i = 0; i < 2; i++) {
        b.x[i] = (t.width() - span) / 2 + i * (b.w + gap);
        b.y[i] = t.height() - 6 - btnH();
    }
    return b;
}

int heightOf(const Entry& e) {
    return (e.kind == SenseWifiKind::HEAD_SAVED || e.kind == SenseWifiKind::HEAD_FOUND)
               ? headH() + ROW_GAP
               : rowH() + ROW_GAP;
}

void rebuild(const DetectionEngine& eng) {
    s_n = 0;
    const uint8_t ns = OtaWifi::savedCount();
    if (ns) {
        s_ent[s_n++].kind = SenseWifiKind::HEAD_SAVED;
        for (uint8_t i = 0; i < ns && s_n < MAX_ENTRIES; i++) {
            Entry& e = s_ent[s_n++];
            e.kind = SenseWifiKind::SAVED;
            e.open = false;
            snprintf(e.ssid, sizeof e.ssid, "%s", OtaWifi::savedSsidAt(i));
        }
    }
    // Discovered: what the raw scan can hear, strongest first, ignoring
    // networks that are already saved and rows with no name.
    struct Found { char ssid[33]; int8_t rssi; bool open; };
    Found f[MAX_FOUND];
    int nf = 0;
    const uint8_t nr = eng.rawWifiCount();
    for (uint8_t i = 0; i < nr && nf < MAX_FOUND; i++) {
        const char* ssid = eng.rawWifiSsid(i);
        if (!ssid || !ssid[0]) continue;
        if (OtaWifi::savedIndexOf(ssid) >= 0) continue;
        bool dup = false;
        for (int k = 0; k < nf; k++) if (!strcmp(f[k].ssid, ssid)) { dup = true; break; }
        if (dup) continue;
        Found& x = f[nf++];
        snprintf(x.ssid, sizeof x.ssid, "%s", ssid);
        x.rssi = eng.rawWifiRssi(i);
        x.open = eng.rawWifiOpen(i);
    }
    for (int i = 1; i < nf; i++) {
        Found v = f[i];
        int k = i - 1;
        while (k >= 0 && f[k].rssi < v.rssi) { f[k + 1] = f[k]; k--; }
        f[k + 1] = v;
    }
    if (nf) {
        s_ent[s_n++].kind = SenseWifiKind::HEAD_FOUND;
        for (int i = 0; i < nf && s_n < MAX_ENTRIES; i++) {
            Entry& e = s_ent[s_n++];
            e.kind = SenseWifiKind::FOUND;
            e.open = f[i].open;
            snprintf(e.ssid, sizeof e.ssid, "%s", f[i].ssid);
        }
    }
}

int rowsThatFit(TFT_eSPI& t, int barTop) {
    const int room = barTop - 4 - ROW_Y0;
    int y = 0, n = 0;
    for (int i = 0; i < s_n; i++) {
        const int h = heightOf(s_ent[i]);
        if (y + h > room) break;
        y += h;
        n++;
    }
    return n < 1 ? 1 : n;
}

void clampScroll(int fit) {
    if (s_scroll > s_n - fit) s_scroll = s_n - fit;
    if (s_scroll < 0) s_scroll = 0;
}

void signalBars(TFT_eSPI& t, int x, int yBottom, int8_t rssi) {
    const int bars = rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1;
    for (int i = 0; i < 4; i++) {
        const int bh = 3 + i * 3;
        t.fillRect(x + i * 4, yBottom - bh, 3, bh, i < bars ? Theme::CYAN : Theme::W95_SHADOW);
    }
}

}  // namespace

void uiSenseWifiInit(TFT_eSPI& t) {
    s_n = 0;
    s_scroll = 0;
    s_selected = -1;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

void uiSenseWifiSelect(int row) { s_selected = row; }
int  uiSenseWifiSelected()      { return s_selected; }

void uiSenseWifiScrollBy(int delta) {
    s_scroll += delta;
    if (s_scroll < 0) s_scroll = 0;
    if (s_scroll > s_n) s_scroll = s_n;
}

void uiSenseWifiTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng) {
    rebuild(eng);
    const Bar b = bar(t);
    const int fit = rowsThatFit(t, b.y[0]);
    clampScroll(fit);

    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
    Theme::drawTitleBar(t, ">> SENSE WIFI <<");
    Theme::bodyFontOn(t);
    t.setTextWrap(false);
    const int w = t.width();

    if (!s_n && !eng.rawWifiScanDone()) {
        t.setTextColor(Theme::CYAN, Theme::BG);
        t.setCursor(10, ROW_Y0 + 6);
        t.print("SCANNING...");
    }

    int y = ROW_Y0;
    for (int i = s_scroll; i < s_n; i++) {
        const Entry& e = s_ent[i];
        const int h = heightOf(e);
        if (y + h > b.y[0] - 4) break;
        if (e.kind == SenseWifiKind::HEAD_SAVED || e.kind == SenseWifiKind::HEAD_FOUND) {
            t.setTextColor(Theme::VAPOR_PURPLE, Theme::BG);
            t.setCursor(10, y + 2);
            t.print(e.kind == SenseWifiKind::HEAD_SAVED ? "SAVED" : "DISCOVERED");
        } else {
            const bool sel = i == s_selected;
            if (sel) t.fillRect(8, y, w - 16, rowH(), Theme::TASKBAR);
            t.setTextColor(Theme::WHITE, sel ? Theme::TASKBAR : Theme::BG);
            t.setCursor(14, y + (Theme::large() ? 8 : 4));
            t.print(e.ssid);
            if (e.kind == SenseWifiKind::SAVED) {
                t.setTextColor(Theme::CYAN, sel ? Theme::TASKBAR : Theme::BG);
                t.setCursor(w - 14 - t.textWidth("SAVED"), y + (Theme::large() ? 8 : 4));
                t.print("SAVED");
            } else {
                const char* tag = e.open ? "OPEN" : "LOCK";
                const int tagW = t.textWidth(tag);
                t.setTextColor(e.open ? Theme::GREEN : Theme::AMBER, sel ? Theme::TASKBAR : Theme::BG);
                t.setCursor(w - 14 - tagW, y + (Theme::large() ? 8 : 4));
                t.print(tag);
                const int i2 = 0;
                for (uint8_t k = 0; k < eng.rawWifiCount(); k++) {
                    const char* ss = eng.rawWifiSsid(k);
                    if (ss && !strcmp(ss, e.ssid)) {
                        signalBars(t, w - 14 - tagW - 28, y + rowH() - 4, eng.rawWifiRssi(k));
                        break;
                    }
                }
                (void)i2;
            }
        }
        y += h;
    }
    if (s_n && eng.rawWifiScanDone() && s_n <= fit && s_scroll == 0) {
        // everything fits
    }
    // Scroll hint when more rows exist than fit.
    if (s_n > fit) {
        t.setTextColor(Theme::W95_SHADOW, Theme::BG);
        t.setCursor(w - 16, ROW_Y0 - 12);
        t.print("^v");
    }

    Theme::drawWin95Button(t, b.x[0], b.y[0], b.w, btnH(), "RESCAN", false);
    Theme::drawWin95Button(t, b.x[1], b.y[1], b.w, btnH(), "BACK",   false);
    Theme::bodyFontOff(t);
    Theme::drawToast(t, now);
}

SenseWifiHit uiSenseWifiHit(TFT_eSPI& t, int x, int y, const DetectionEngine& eng, int* row) {
    rebuild(eng);
    const Bar b = bar(t);
    const int fit = rowsThatFit(t, b.y[0]);
    clampScroll(fit);
    int ry = ROW_Y0;
    for (int i = s_scroll; i < s_n; i++) {
        const Entry& e = s_ent[i];
        const int h = heightOf(e);
        if (ry + h > b.y[0] - 4) break;
        if ((e.kind == SenseWifiKind::SAVED || e.kind == SenseWifiKind::FOUND) &&
            y >= ry && y < ry + rowH() + ROW_GAP && x >= 8 && x <= t.width() - 8) {
            if (row) *row = i;
            return SenseWifiHit::ROW;
        }
        ry += h;
    }
    if (in(x, y, b.x[0], b.y[0], b.w, btnH())) return SenseWifiHit::RESCAN;
    if (in(x, y, b.x[1], b.y[1], b.w, btnH())) return SenseWifiHit::BACK;
    return SenseWifiHit::NONE;
}

SenseWifiKind uiSenseWifiKind(int row) {
    if (row < 0 || row >= s_n) return SenseWifiKind::HEAD_FOUND;
    return s_ent[row].kind;
}

const char* uiSenseWifiSsid(int row) {
    if (row < 0 || row >= s_n) return "";
    return s_ent[row].ssid;
}

bool uiSenseWifiOpen(int row) {
    if (row < 0 || row >= s_n) return false;
    return s_ent[row].open;
}

// ---- the mode chooser: STANDARD or COMPANION, before the WiFi picker --------
// STANDARD is one board and its own radio, with a router. COMPANION is the
// helper boards' heat map, which needs no WiFi network.
namespace {
struct ModeGeom { int x[2], y, w[2], h, backX, backY, backW; };
ModeGeom modeGeom(TFT_eSPI& t) {
    ModeGeom g;
    g.h = Theme::dialogBtnH(28);
    const int gap = 8;
    int bw = (t.width() - 16 - gap) / 2;
    if (bw > 150) bw = 150;
    const int span = 2 * bw + gap;
    g.x[0] = (t.width() - span) / 2; g.w[0] = bw;
    g.x[1] = g.x[0] + bw + gap;      g.w[1] = bw;
    g.y = t.height() / 2 - g.h / 2;
    g.backW = bw;
    g.backX = (t.width() - bw) / 2;
    g.backY = t.height() - 6 - g.h;
    return g;
}
}  // namespace

void uiSenseModeInit(TFT_eSPI& t) {
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

void uiSenseModeTick(TFT_eSPI& t, uint32_t now) {
    const ModeGeom g = modeGeom(t);
    const int W = t.width(), H = t.height();
    t.fillRect(0, 0, W, H, Theme::BG);
    Theme::drawTitleBar(t, ">> HUMAN SENSING <<");
    Theme::bodyFontOn(t);
    t.setTextWrap(false);
    t.setTextDatum(MC_DATUM);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.drawString("CHOOSE MODE", W / 2, g.y - 26);
    if (H >= 200) {
        t.setTextColor(Theme::WHITE, Theme::BG);
        t.drawString("STANDARD: PAIR WITH A WIFI NETWORK AND USE THIS BOARD'S ANTENNA", W / 2, g.y + g.h + 18);
        t.drawString("COMPANION: USE HELPER BOARDS TO CREATE A HEATMAP", W / 2, g.y + g.h + 32);
    }
    t.setTextDatum(TL_DATUM);
    Theme::bodyFontOff(t);
    Theme::drawWin95Button(t, g.x[0], g.y, g.w[0], g.h, "STANDARD", false);
    Theme::drawWin95Button(t, g.x[1], g.y, g.w[1], g.h, "COMPANION", false);
    Theme::drawWin95Button(t, g.backX, g.backY, g.backW, g.h, "BACK", false);
    Theme::drawToast(t, now);
}

SenseModeHit uiSenseModeHit(TFT_eSPI& t, int x, int y) {
    const ModeGeom g = modeGeom(t);
    if (in(x, y, g.x[0], g.y, g.w[0], g.h)) return SenseModeHit::STANDARD;
    if (in(x, y, g.x[1], g.y, g.w[1], g.h)) return SenseModeHit::COMPANION;
    if (in(x, y, g.backX, g.backY, g.backW, g.h)) return SenseModeHit::BACK;
    return SenseModeHit::NONE;
}
