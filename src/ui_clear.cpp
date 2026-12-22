// SquachWatch-CYD — clear (idle) screen implementation
#include "ui_clear.h"
#if SQUACH_LORA && (defined(TDECK_PLUS) || defined(WIO_TRACKER_L2_PRO))
#include "ui_lorachat.h"   // the LORA n NEW pill: the tiles drop under it while it is up
#endif
#include "clock.h"      // the watch's corner clock
#include "draw_band.h"
#include "december.h"
#include "frame_prof.h"
// Needed this early: the message helpers sit up with the visit machine,
// above where the rest of this file pulls these in.
#include "theme.h"
#include "security.h"   // the lock icon the counter tiles keep clear of
#include "settings.h"
#include "meshtalk.h"
#include "idle_events.h"
#if SQUACH_MESH
#include "squachmesh.h"
#include "detection.h"
#include "ignore_list.h"   // the NEARBY headline leaves ignored and snoozed devices out
#include "my_alerts.h"     // MY ALERTS takes the twelfth counter while its list is in use
#include <esp_system.h>
#if defined(CYD_GPS)
#include "gnss.h"       // the GPS label in the top bar
#if defined(CYD_GPS)
#include "wardrive.h"   // the Cardputer's wardrive tag in the same spot
#endif
#endif
#endif

static uint8_t s_hitsThisBoot = 0;


// ---- the watch/hunt indicator ------------------------------------------------
// Until this existed, a watch was invisible: its label was drawn in exactly one
// place, the alert screen, which only appears when the target comes back into
// range AND the 30s cooldown has passed. Set one and walk away and there was no
// way to learn it was still running -- or that you had set one at all.
//
// In the TITLE BAR's empty middle, not down by the counters. The bottom-left
// corner looked free and is not: the landscape counter row is 312px wide on a
// 320px screen, so it starts at x=4 -- exactly where this sat -- and
// drawCounterLine() runs later in the same tick and painted over it. Portrait
// is worse: that row overflows the screen. The renders showed no pill at all.
//
// drawTitleBar() paints the gear (x 0..28), the rotate icon (right 28px) and
// the lock (26px inside that right group) and throws its title argument away,
// so the span between them is genuinely empty -- and it is drawn BEFORE this,
// which is what makes the placement safe rather than merely available.
//
// Unlike the squad badge this draws in boring mode too: it is not about
// Squachy, it is the state of a detection feature, and boring mode keeps all
// of those.
static bool    s_watchPillOn = false;

// The watch's corner clock: 12-hour, cyan on a black tile like the icons, just
// left of whichever right-hand icons are showing (the corner itself when
// rotation is locked, the default). Only once the time is real -- a guessed or
// unset clock draws nothing. Drawn straight after the background, BEFORE
// Squachy, the visitor and every speech bubble, so a bubble that reaches the
// top band covers the clock rather than the clock cutting a hole in the
// bubble. Returns where the WATCH pill's free span must end, or -1.
static int16_t s_cornerClockPillR = -1;

// ---- the battery gauge: a lava lamp -------------------------------------------
// Picked from the battery lab (2026-10-10): a vaporwave lava lamp under the
// menu icon, filled to the charge, with no box behind it -- a one-pixel
// outline traced round its shape instead, glowing the lava's colour beside
// the lit glass. Blobs rise and sink; on the cable they bubble faster and the
// lamp brightens, bubbles stream up, its glowing edge beats and a rainbow
// scrolls through the cap and base; under 10% it
// flickers like a dying bulb; full, it twinkles.
// The lava drifts pink -> purple -> cyan, the theme's own colours.
//
// The art is 11 x 19 "pixels", doubled on the 3.5in. It is built in a small
// grid first, so the outline can be traced round whatever got drawn, and then
// goes on the screen as runs -- about 40 fillRects a frame, not 300.
static BatterySource s_battSrc = nullptr;
void uiClearSetBatterySource(BatterySource fn) { s_battSrc = fn; }
bool uiClearHasBattery() { return s_battSrc != nullptr; }
bool uiClearBatteryNow(uint8_t& pct, bool& charging) { return s_battSrc && s_battSrc(pct, charging); }

static float lampHash(uint32_t a, uint32_t b) {
    uint32_t h = (a * 374761393u + b * 668265263u) ^ 0x5bd1e995u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)(h ^ (h >> 16)) / 4294967295.0f;
}

// Full-strength colour at `deg` round the colour wheel, 0..359.
static uint16_t lampRainbow(uint16_t deg) {
    const uint8_t f = (uint8_t)((deg % 60) * 255 / 60);
    uint8_t r, g, b;
    switch (deg / 60) {
        case 0:  r = 255;     g = f;       b = 0;       break;
        case 1:  r = 255 - f; g = 255;     b = 0;       break;
        case 2:  r = 0;       g = 255;     b = f;       break;
        case 3:  r = 0;       g = 255 - f; b = 255;     break;
        case 4:  r = f;       g = 0;       b = 255;     break;
        default: r = 255;     g = 0;       b = 255 - f; break;
    }
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// Where the lamp goes: h2 is the size of one art pixel in HALF pixels (so it
// can be 1.5), and (ox, oy) the top left of its outline. Small screens: under
// the menu icon. The 3.5in draws it triple size (asked for 2026-10-10), under the
// menu icon in both orientations. Portrait's two-line speech bubble overlaps
// the side of the glass, and that is wanted: the bubble is drawn later and
// sits on top, like any other bubble over the background.
// The 320-wide boards draw it double, hard against the left edge (asked for
// 2026-10-12, on the Marauder V8); the art's outline column is x -1, so ox = s
// puts that on pixel 0. The 240-wide screens go hard against the left edge
// too, and the watches draw it one and a half times (both asked for
// 2026-10-13, on the T-Watch); the 135-row sticks keep it as drawn.
static void lampPlace(TFT_eSPI& t, int& h2, int& ox, int& oy) {
    h2 = Theme::large() ? 6 : t.width() >= 320 ? 4 : Theme::compact() ? 2 : 3;
    ox = 0;
    oy = Theme::TITLE_ICON_BAND_H + 3 - h2 / 2;     // art row 0 where it always was
}

static void drawLavaLamp(TFT_eSPI& t, uint32_t now, uint8_t L, bool chg) {
    // Art x -1..11 and y -1..19: the lamp plus a ring for its outline.
    static const int GW = 13, GH = 21;
    uint16_t col[GH][GW];
    uint8_t  kind[GH][GW] = {};          // 0 nothing, 1 lamp, 2 outline
    auto put = [&](int x, int y, uint16_t c) {
        if (x < -1 || x > 11 || y < -1 || y > 19) return;
        kind[y + 1][x + 1] = 1; col[y + 1][x + 1] = c;
    };
    auto fill = [&](int x, int y, int w, int h, uint16_t c) {
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) put(x + i, y + j, c);
    };
    // The glass widens from 5 wide under the cap to 9 at the base.
    auto glass = [](int y, int& a, int& z) {
        const float hw = 2.0f + (float)(y - 3) / 11.0f * 2.5f;
        a = (int)lroundf(5.0f - hw); z = (int)lroundf(5.0f + hw);
    };
    const bool low = L <= 10 && !chg;
    const int  n   = (int)lroundf(12.0f * L / 100.0f);   // rows of lava, of 12

    const uint16_t metal  = Theme::PURPLE;
    const uint16_t metalD = Theme::blend(Theme::PURPLE, TFT_BLACK, 90);
    const float k = (sinf((float)now / 1800.0f) + 1.0f) * 0.5f;
    const uint16_t hue = k < 0.5f
        ? Theme::blend(Theme::VAPOR_PINK, Theme::VAPOR_PURPLE, (uint16_t)(k * 2.0f * 256.0f))
        : Theme::blend(Theme::VAPOR_PURPLE, Theme::CYAN, (uint16_t)((k - 0.5f) * 2.0f * 256.0f));
    uint16_t liq = hue;
    if (low && lampHash(1, now / 90) > 0.55f) liq = Theme::blend(hue, TFT_BLACK, 179);
    if (chg) liq = Theme::blend(hue, TFT_WHITE, (uint16_t)((0.15f + 0.15f * sinf((float)now / 150.0f)) * 256.0f));
    const uint16_t liqEdge   = Theme::blend(liq, TFT_BLACK, 102);
    const uint16_t emptyFill = 0x2065;   // ( 35, 12, 45)
    const uint16_t emptyEdge = 0x51ED;   // ( 80, 60,110)

    // The cap and base: purple, or on the cable a rainbow scrolling through
    // them row by row, one lap every two seconds or so.
    auto metalRow = [&](int y, bool dark) -> uint16_t {
        if (!chg) return dark ? metalD : metal;
        const uint16_t c = lampRainbow((uint16_t)((now / 6 + (uint32_t)y * 24u) % 360u));
        return dark ? Theme::blend(c, TFT_BLACK, 90) : c;
    };
    fill(4, 0, 3, 1, metalRow(0, false)); fill(3, 1, 5, 1, metalRow(1, false)); fill(3, 2, 5, 1, metalRow(2, true));
    for (int y = 3; y <= 14; y++) {
        int a, z; glass(y, a, z);
        const bool filled = 14 - y < n;
        for (int x = a; x <= z; x++) {
            const bool edge = x == a || x == z;
            put(x, y, filled ? (edge ? liqEdge : liq) : (edge ? emptyEdge : emptyFill));
        }
    }
    if (n > 1) {
        const float sp = chg ? 2.5f : 1.0f;
        static const float PH[3] = { 0.0f, 1.7f, 3.1f };
        for (int i = 0; i < 3; i++) {
            const uint16_t c = i == 1 ? Theme::CYAN : Theme::VAPOR_YELLOW;
            const float ph = (float)now * sp / 900.0f + PH[i];
            const int yy = 14 - (int)lroundf((sinf(ph) + 1.0f) * 0.5f * (float)(n - 1));
            int a, z; glass(yy, a, z);
            const int xx = (int)lroundf(5.0f + sinf(PH[i] * 3.0f + i) * (float)(z - a) / 4.0f);
            put(xx, yy, c); put(xx + 1, yy, c);
            const int y2 = yy + (cosf(ph) > 0.0f ? 1 : -1);
            if (14 - y2 < n && y2 <= 14) put(xx, y2, c);
        }
    }
    if (chg && n >= 2) {
        // On the cable: a stream of bubbles racing up through the lava, so
        // charging reads from across the room and not only side by side.
        const uint16_t fizz = Theme::blend(hue, TFT_WHITE, 200);
        static const uint8_t BX[3] = { 4, 6, 5 };
        for (int i = 0; i < 3; i++) {
            const uint32_t ph = (now + (uint32_t)i * 233u) % 700u;
            const int yy = 14 - (int)(ph * (uint32_t)n / 700u);
            if (yy > 14 - n) put(BX[i] + (int)((now / 140 + i) % 2), yy, fizz);
        }
    }
    fill(2, 15, 7, 1, metalRow(15, true)); fill(2, 16, 7, 1, metalRow(16, false));
    fill(2, 17, 7, 1, metalRow(17, false)); fill(1, 18, 9, 1, metalRow(18, false));
    if (L >= 100 && (now / 300) % 2 == 0) put(5, 0, TFT_WHITE);

    // The outline: every empty neighbour of the lamp. Black, except beside
    // the lit part of the glass, where it glows the lava's colour.
    // On the cable the glow beats, bright to dim, about once a second.
    const uint16_t glow = chg
        ? Theme::blend(hue, TFT_BLACK, (uint16_t)(60.0f + 110.0f * (0.5f + 0.5f * sinf((float)now / 160.0f))))
        : Theme::blend(hue, TFT_BLACK, 154);
    for (int gy = 0; gy < GH; gy++) for (int gx = 0; gx < GW; gx++) {
        if (kind[gy][gx]) continue;
        bool touch = false;
        for (int dy = -1; dy <= 1 && !touch; dy++) for (int dx = -1; dx <= 1; dx++) {
            const int ny = gy + dy, nx = gx + dx;
            if (ny >= 0 && ny < GH && nx >= 0 && nx < GW && kind[ny][nx] == 1) { touch = true; break; }
        }
        if (!touch) continue;
        const int y = gy - 1;
        kind[gy][gx] = 2;
        col[gy][gx] = (y >= 3 && y <= 14 && 14 - y < n) ? glow : TFT_BLACK;
    }

    int h2, ox, oy;
    lampPlace(t, h2, ox, oy);
    // Each art pixel's edges land on whole pixels, so at 1.5 the rows and
    // columns come out 1 and 2 pixels by turns, with no gaps.
    for (int gy = 0; gy < GH; gy++) {
        const int y0 = oy + (gy * h2 >> 1), y1 = oy + ((gy + 1) * h2 >> 1);
        int gx = 0;
        while (gx < GW) {
            if (!kind[gy][gx]) { gx++; continue; }
            const uint16_t c = col[gy][gx];
            int run = 1;
            while (gx + run < GW && kind[gy][gx + run] && col[gy][gx + run] == c) run++;
            const int x0 = ox + (gx * h2 >> 1), x1 = ox + ((gx + run) * h2 >> 1);
            t.fillRect(x0, y0, x1 - x0, y1 - y0, c);
            gx += run;
        }
    }
}

// Asks the board for its battery once a second, and draws the lamp when there
// is a cell to show.
// The battery as last read: once a second at most. False with no cell to show.
static bool battRead(uint32_t now, uint8_t& pctOut, bool& chgOut) {
    if (!s_battSrc) return false;
    static uint32_t at = 0;
    static bool     has = false, chg = false;
    static uint8_t  pct = 0;
    if (!at || now - at >= 1000) {
        at = now ? now : 1;
        has = s_battSrc(pct, chg);
        if (pct > 100) pct = 100;
    }
    pctOut = pct; chgOut = chg;
    return has;
}

static void drawBatteryGauge(TFT_eSPI& t, uint32_t now) {
    // TERMINAL MODE has its own battery, in the LOG's title bar: the lamp
    // stood on the LOG's title and its TIME heading.
    if (Settings::boringMode() || !Settings::lavaLamp()) return;   // LAVA LAMP OFF (#132)
    uint8_t pct; bool chg;
    if (!battRead(now, pct, chg)) return;
    int h2, ox, oy;
    lampPlace(t, h2, ox, oy);
    if (DrawBand::has(oy, oy + (21 * h2 >> 1))) drawLavaLamp(t, now, pct, chg);
}

#if defined(TWATCH_S3)
void twatchGpsBadge(TFT_eSPI& t);   // main.cpp: the GPS counter, top centre, while the GPS is on
#endif
#if SQUACH_LORA && (defined(TWATCH_S3) || defined(TDECK_PLUS) || defined(WIO_TRACKER_L2_PRO))
void twatchLoraBadge(TFT_eSPI& t);  // main.cpp: LORA n NEW, under it, while chats are unread
#endif
#if defined(TWATCH_S3)
static int16_t drawCornerClock(TFT_eSPI& t, int w) {
    if (!Clock::trusted()) return -1;
    char tm[8];
    Clock::formatTime(tm, sizeof tm, !Settings::clock24Hour());
    t.setTextSize(2);
    const int icons = Theme::titleBarRightIconsX(w);
    const int right = icons - (icons < w ? 2 : 4);
    const int tw = t.textWidth(tm) - 2;   // no spacing column after the last glyph
    const int x = right - tw;
    t.fillRect(x - 3, 0, tw + 6, 20, TFT_BLACK);
    t.setTextColor(Theme::CYAN, TFT_BLACK);
    t.setCursor(x, 3);
    t.print(tm);
    return (int16_t)(x - 3 - 4);
}
#endif
#if defined(CYD_GPS)
// The GPS label, left of the right-hand icons in the top bar: there only
// while the GPS has a fresh fix (or a bench fix typed in on the console), and
// always red, whatever the theme or the rain colour (2026-10-18). Drawn
// straight after the background like the watch's corner clock. Returns where
// the WATCH pill's free span must end, or -1.
static const int GPS_LABEL_W_PLAIN = 22;
#if defined(CARDPUTER_ADV)
// With wardrive on, the label is a wardrive tag: green rows written, amber
// satellites heard while it waits, red when there is no GPS or no card.
// With it off, the label is the one every GPS board has.
static const int GPS_LABEL_W_WD = 52;
static int gpsLabelW() { return Wardrive::enabled() ? GPS_LABEL_W_WD : GPS_LABEL_W_PLAIN; }
static bool gpsLabelShown() { return Wardrive::enabled() || Gnss::fresh(millis()) || Gnss::faked(); }
static void wardriveTag(char* buf, size_t n, uint16_t& col) {
    const uint32_t now = millis();
    const bool talking = Gnss::lastGoodMs() && now - Gnss::lastGoodMs() < 5000;
    const Wardrive::SdState st = Wardrive::sdState(now);
    const uint32_t r = Wardrive::written();
    if (st == Wardrive::SdState::NO_CARD)         { snprintf(buf, n, "NO CARD"); col = Theme::RED; }
    else if (st == Wardrive::SdState::LOW_MEMORY) { snprintf(buf, n, "WD MEM"); col = Theme::RED; }
    else if (!talking)                            { snprintf(buf, n, "NO GPS"); col = Theme::RED; }
    else if (st == Wardrive::SdState::LOGGING) {
        if (r < 10000) snprintf(buf, n, "WD %lu", (unsigned long)r);
        else           snprintf(buf, n, "WD %lu.%luK", (unsigned long)(r / 1000), (unsigned long)(r / 100 % 10));
        col = Theme::GREEN;
    }
    else { snprintf(buf, n, "WD %u SAT", Gnss::sky().heard); col = Theme::AMBER; }
}
#else
static int gpsLabelW() { return GPS_LABEL_W_PLAIN; }
static bool gpsLabelShown() { return Gnss::fresh(millis()) || Gnss::faked(); }
#endif
static int16_t drawGpsLabel(TFT_eSPI& t, int w) {
    if (!gpsLabelShown()) return -1;
    uint16_t col = 0xF800;          // TFT_RED, not a theme colour
    char txt[12] = "GPS";
#if defined(CARDPUTER_ADV)
    if (Wardrive::enabled()) wardriveTag(txt, sizeof txt, col);
#endif
    const int lw = gpsLabelW();
    const int right = Theme::titleBarRightIconsX(w) - 2;
    const int x = right - lw;
    t.setTextSize(1);
    t.fillRect(x, 0, lw, 20, TFT_BLACK);
    t.setTextColor(col, TFT_BLACK);
    t.setCursor(x + (lw - (t.textWidth(txt) - 1)) / 2, 6);
    t.print(txt);
    return (int16_t)(x - 4);
}
#endif
static int16_t s_wpX = 0, s_wpY = 0, s_wpW = 0, s_wpH = 0;

// spanR: the right end of the free span. -1 keeps the old fixed reserve for
// the rotate button and the padlock; the watch passes the corner clock's
// left edge instead, which already sits left of both.
static void drawWatchPill(TFT_eSPI& t, int screenW, bool watching, bool hunting, int spanR = -1) {
    // HUNT wins the label when both are set: it is the active, look-at-me mode.
    // The two are independent slots (see DetectionEngine), so both can be on.
    const char* txt = hunting ? "HUNT" : "WATCH";
    const uint16_t accent = hunting ? Theme::AMBER : Theme::CYAN;
    t.setTextSize(1);
    // 16 in a 20px bar: two rows of clearance top and bottom.
    const int bh = 16;
    const int bw = 16 + t.textWidth(txt) + 7;
    // Left edge of the free span, past the gear. The right limit is the rotate
    // icon (28) plus the lock (26) -- reserve both whether or not either is
    // showing, so the pill cannot move when a PIN is set or rotation locked.
    const int spanL = 32;
    if (spanR < 0) spanR = screenW - 54;
    int x = spanL + ((spanR - spanL) - bw) / 2;
    if (x < spanL) x = spanL;
    const int y = (20 - bh) / 2;
    t.fillRoundRect(x, y, bw, bh, 4, Theme::BG);
    t.drawRoundRect(x, y, bw, bh, 4, accent);
    // An eye: open for a passive watch, with a line through it for a hunt.
    t.drawCircle(x + 9, y + bh / 2, 4, accent);
    t.fillCircle(x + 9, y + bh / 2, 1, accent);
    if (hunting) t.drawFastHLine(x + 3, y + bh / 2, 12, accent);
    t.setTextColor(accent, Theme::BG);
    t.setCursor(x + 16, y + (bh - 8) / 2);
    t.print(txt);
    // A finger-sized target: the bar is only 20px tall, so grow downward.
    s_wpX = (int16_t)(x - 4); s_wpY = (int16_t)0;
    s_wpW = (int16_t)(bw + 8); s_wpH = (int16_t)(bh + 14);
    s_watchPillOn = true;
}

// The counter tiles as last drawn, each with the column it counts.
struct CounterTile { int16_t x, y, w, h; DetectionType type; };
static const uint8_t TILE_MAX = 12;
static CounterTile s_tiles[TILE_MAX];
static uint8_t     s_tileN = 0;

// The NEARBY headline's last drawn rectangle, grown to a finger-sized target.
// CLASSIC only.
static bool    s_nearbyOn = false;
static int16_t s_nbX = 0, s_nbY = 0, s_nbW = 0, s_nbH = 0;

bool uiClearNearbyHit(int x, int y) {
    return s_nearbyOn &&
           x >= s_nbX && x < s_nbX + s_nbW && y >= s_nbY && y < s_nbY + s_nbH;
}

bool uiClearCounterHit(int x, int y, DetectionType& column) {
    // A few pixels past the tile each way: they are only 12 rows tall.
    for (uint8_t i = 0; i < s_tileN; i++) {
        const CounterTile& c = s_tiles[i];
        if (x >= c.x - 3 && x < c.x + c.w + 3 && y >= c.y - 3 && y < c.y + c.h + 3) {
            column = c.type;
            return true;
        }
    }
    return false;
}

uint8_t uiClearCounterStops(int16_t* xs, int16_t* ys, uint8_t cap) {
    uint8_t n = 0;
    for (uint8_t i = 0; i < s_tileN && n < cap; i++, n++) {
        xs[n] = (int16_t)(s_tiles[i].x + s_tiles[i].w / 2);
        ys[n] = (int16_t)(s_tiles[i].y + s_tiles[i].h / 2);
    }
    return n;
}

bool uiClearWatchPillHit(int x, int y) {
    return s_watchPillOn &&
           x >= s_wpX && x < s_wpX + s_wpW && y >= s_wpY && y < s_wpY + s_wpH;
}


void uiClearInit(TFT_eSPI& t) {
    // fillScreen() relies on TFT_eSPI's base-class width/height, which
    // TFT_eSprite::createSprite() never updates — it leaves stale
    // remnants of whatever screen was drawn before when t is a sprite.
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

static const char* counterLabel(DetectionType t) {
    switch (t) {
        case DetectionType::FLOCK:       return "FLOCK";
        case DetectionType::AXON:        return "AXON";
        // Not just Meta any more -- Snap Spectacles and Luxottica land here too.
        case DetectionType::META:        return "GLASS";
        case DetectionType::SKIMMER:     return "SKIM";
        // AIRTAG doubles as the combined "TRACKER" bucket here -- see
        // counterCount() below. GOOGLE_TAG/TILE/SAMSUNG_TAG keep their
        // own labels everywhere else (LOG screen, colors, vendor
        // names); this is just the compact main-screen row folding all
        // four BLE-tracker types into one column to save space. RING
        // folds into CAM the same way.
        case DetectionType::AIRTAG:      return "TRACKER";
        case DetectionType::DRONE:       return "DRONE";
        case DetectionType::RAVEN:       return "RAV";
        case DetectionType::ALPR:        return "ALPR";
        case DetectionType::CAMERA:      return "CAM";
        case DetectionType::SAMSUNG_TAG: return "STAG";
        case DetectionType::GOOGLE_TAG:  return "GTAG";
        case DetectionType::TILE:        return "TILE";
        case DetectionType::RING:        return "RING";
        // Four letters, like HACK: this row is packed six-across.
        case DetectionType::IBEACON:     return "BCON";
        case DetectionType::DEAUTH:      return "DEAUTH";
        case DetectionType::EVILTWIN:    return "EVIL";
        // Four letters, not "HACKER": this row is packed six-across in
        // landscape and four-across on a 240px portrait panel. EVILTWIN
        // keeps its own label everywhere else -- it just does not get its
        // own column here, because its count is inside this one.
        case DetectionType::HACKER:      return "HACK";
        case DetectionType::LORAWAN:     return "LWAN";
        case DetectionType::MINE:        return "MINE";
        default:                         return "?";
    }
}

// GOOGLE_TAG, TILE and SAMSUNG_TAG's counts fold into AIRTAG's here
// (see counterLabel's "TRACKER" case above) -- they're still tracked
// and displayed as their own distinct types everywhere else (LOG
// screen, colors, vendor labels), just combined into one number/column
// on this compact row to free up space, especially under the 4-per-row
// portrait cap.
//
// SAMSUNG_TAG joined the fold when EVILTWIN was added: they're all
// "something is quietly tracking you" and read fine as one number,
// whereas a rogue AP is a different kind of problem and had nowhere to
// go. It has somewhere to go now -- HACKER, below. Row stays at 12
// columns either way, so the layout has never moved.
// MY ALERTS takes the twelfth column while its list has anything in it, and
// beacons (which otherwise have that column) fold into TRACKER for as long as
// it does -- they are filed with the trackers everywhere else already. Twelve
// columns either way, so the row never grows into Squachy's band.
static bool mineColumn()   { return MyAlerts::count() > 0; }
static bool beaconFolded() { return mineColumn() && Settings::typeEnabled(DetectionType::IBEACON); }

static uint16_t counterCount(const DetectionEngine& eng, DetectionType t) {
    uint16_t n = eng.countByType(t);
    if (t == DetectionType::AIRTAG && beaconFolded()) n += eng.countByType(DetectionType::IBEACON);
    if (t == DetectionType::AIRTAG) {
        n += eng.countByType(DetectionType::GOOGLE_TAG)
           + eng.countByType(DetectionType::TILE)
           + eng.countByType(DetectionType::SAMSUNG_TAG);
    }
    // A Ring doorbell is a camera, and on a row this tight that is the
    // level the column needs to work at. It keeps its own type, colour,
    // icon and name everywhere else -- the LOG still says RING -- and the
    // column it gives up is what makes room for beacons below.
    if (t == DetectionType::CAMERA) {
        n += eng.countByType(DetectionType::RING);
        // A smart speaker is a microphone in the room, which is the question
        // the CAM column answers in a hotel: what in here is recording?
        n += eng.countByType(DetectionType::LISTENER);
    }
    // EVILTWIN folds into HACKER the same way, and for a better reason than
    // saving a column: a rogue AP is not a category of hardware, it is a
    // thing pentest hardware DOES. A Pineapple running PineAP karma is an
    // evil twin -- the same box, seen by its behaviour instead of by its
    // signature. Counting them apart would split one device across two
    // columns and read as two problems.
    if (t == DetectionType::HACKER) {
        n += eng.countByType(DetectionType::EVILTWIN);
    }
    return n;
}

// A counter tile drawn as a Windows XP taskbar button: a rounded box with a
// glossy blue gradient, a small square "tray icon" in the device's own
// colour, and white bold text. state 0 lit, 1 flashing for attention (XP's
// orange), 2 greyed out.
static const int XP_ICON_W = 9;     // the icon and the gap after it
static const int XP_ADV    = 7;     // per letter: 5 wide, 1 bolder, 1 gap
static void drawXpTile(TFT_eSPI& t, int x, int y, int w, int h, const char* txt,
                       uint16_t iconCol, uint8_t state, int pad, int k = 1) {
    // Top and bottom of the gradient, then the edge, per state.
    // The blue is the channel's #0099FF at the bottom, lighter up top.
    static const uint16_t TOP[3]  = { 0x661F /* #66C2FF */, 0xFD8A /* #FFB050 */, 0x8C77 /* #8C8EB8 */ };
    static const uint16_t BOT[3]  = { 0x04DF /* #0099FF */, 0xDB02 /* #DC6010 */, 0x4A90 /* #4A5282 */ };
    static const uint16_t EDGE[3] = { 0x0AF5 /* #0A5CA8 */, 0x8A00 /* #884000 */, 0x2929 /* #282448 */ };
    // Black text (asked for 2026-10-05: white on the blue was hard to read).
    // No drop shadow: at this size it only muddied the letters.
    static const uint16_t INK[3]  = { 0x0000, 0x0000, 0x2104 };
    if (state > 2) state = 2;
    for (int r = 1; r < h - 1; r++) {
        // A bright gloss line under the top edge, then the gradient down.
        uint16_t c = Theme::blend(TOP[state], BOT[state], (uint16_t)(r * 256 / (h - 1)));
        if (r == 1) c = Theme::blend(c, 0xFFFF, 110);
        const int inset = (r == 1 || r == h - 2) ? 1 : 0;
        t.drawFastHLine(x + 1 + inset, y + r, w - 2 - 2 * inset, c);
    }
    t.drawRoundRect(x, y, w, h, 3 * k, EDGE[state]);
    // The tray icon: the device's colour in a little bevelled square.
    const int is = 6 * k;
    const int ix = x + pad, iy = y + (h - is) / 2;
    t.fillRect(ix, iy, is, is, state == 2 ? Theme::blend(iconCol, 0x8410, 160) : iconCol);
    t.drawFastHLine(ix, iy, is, 0xFFFF);
    t.drawFastVLine(ix, iy, is, 0xFFFF);
    t.drawFastHLine(ix, iy + is - 1, is, EDGE[state]);
    t.drawFastVLine(ix + is - 1, iy, is, EDGE[state]);
    // Tahoma Bold, near enough: each letter twice, a pixel apart. One
    // letter at a time on a 7-pixel advance: the font's own 6 leaves no gap
    // once the letters are a pixel wider, and they ran together (2026-10-05).
    // k: 2 on the large panels, the whole tile drawn at double size.
    const int ty = y + (h - 8 * k) / 2;
    int tx = ix + XP_ICON_W * k;
    t.setTextColor(INK[state]);
    t.setTextSize(k);
    for (const char* c = txt; *c; c++, tx += XP_ADV * k) {
        t.setCursor(tx, ty);         t.write(*c);
        t.setCursor(tx + 1, ty);     t.write(*c);
    }
    t.setTextSize(1);
}

// The FONTS page's preview: one tile, lit, at the scale the main screen
// draws them. Returns its width.
int uiClearSampleTile(TFT_eSPI& t, int x, int y, const char* txt, uint16_t iconCol) {
    const int k = Theme::xpTileScale();
    const int w = ((int)strlen(txt) * XP_ADV + 10 + XP_ICON_W) * k;
    drawXpTile(t, x, y, w, 12 * k, txt, iconCol, 0, 5 * k, k);
    return w;
}

// CLASSIC's counters: one plain line of LABEL:COUNT pairs.
static void drawCounterLine(TFT_eSPI& t, int w, int y, const DetectionEngine& eng,
                            const DetectionType* types, uint8_t n) {
    // 80, not 56: worst case is 7 entries x up to "XXXXX:999  " (11
    // chars) = 77 -- the old 56-byte buffer was already marginal for
    // 6 entries at high counts and would silently truncate (snprintf
    // is bounds-safe, just visually cuts off) once TILE/RING pushed a
    // line to 7.
    char buf[80] = "";
    int off = 0;
    for (uint8_t i = 0; i < n; i++) {
        off += snprintf(buf + off, sizeof(buf) - off, "%s:%u  ",
                        counterLabel(types[i]), counterCount(eng, types[i]));
    }
    // The trailing gap is spacing between entries, not part of the last one.
    while (off > 0 && buf[off - 1] == ' ') buf[--off] = '\0';
    int tw = t.textWidth(buf);
    const int x = (w - tw) / 2;
    // A dark plate a few pixels past the text, not just the character cells:
    // tight to the glyphs, the numbers read as cut out of whatever the
    // background is doing behind them.
    const int PAD_X = 4, PAD_Y = 2;
    t.fillRect(x - PAD_X, y - PAD_Y, tw + 2 * PAD_X, t.fontHeight() + 2 * PAD_Y, Theme::BG);
    t.setCursor(x, y);
    t.print(buf);
}

// The same folds, asked the other way round: which column a device lands in.
bool uiClearColumnHolds(DetectionType column, DetectionType d) {
    if (d == column) return true;
    switch (column) {
        case DetectionType::AIRTAG:
            return d == DetectionType::GOOGLE_TAG || d == DetectionType::TILE || d == DetectionType::SAMSUNG_TAG ||
                   (d == DetectionType::IBEACON && beaconFolded());
        case DetectionType::CAMERA: return d == DetectionType::RING || d == DetectionType::LISTENER;
        case DetectionType::HACKER: return d == DetectionType::EVILTWIN;
        default:                    return false;
    }
}

// All types in one place, chunked into rows of at most MAX_PER_ROW at
// draw time (see uiClearTick()) instead of two hand-split arrays --
// the old 7-and-6 split ran wide enough on a narrow 240px portrait
// screen that FLOCK (first on the line) got clipped off the left edge
// entirely. A hard per-row cap fixes that on both boards, not just
// AWOK's narrower panel.
//
// THE RULE THIS ROW KEEPS: every type that can be detected is counted in
// one of these columns, whether or not it has one of its own. Three folds
// do that (see counterLabel/counterCount above) -- GOOGLE_TAG, TILE and
// SAMSUNG_TAG into TRACKER, EVILTWIN into HACK, RING into CAM -- which is
// what keeps the row at eleven fixed columns on a screen that has room for
// twelve.
static const DetectionType FIXED_COUNTER_TYPES[] = {
    DetectionType::FLOCK,   DetectionType::AXON,     DetectionType::META,   DetectionType::SKIMMER,
    DetectionType::RAVEN,   DetectionType::AIRTAG,   DetectionType::DRONE,  DetectionType::ALPR,
    DetectionType::CAMERA,  DetectionType::HACKER,   DetectionType::DEAUTH,
};
static const uint8_t FIXED_COUNTER_TYPES_N =
    sizeof(FIXED_COUNTER_TYPES) / sizeof(FIXED_COUNTER_TYPES[0]);
// ...and the twelfth column goes to beacons, but only while the type is
// switched on. It ships off (DEFAULT_OFF in settings.cpp) because one shop
// can put dozens of them in range, so most boards never see this column;
// the one that asked for the type gets it, and the rule above stays true
// without anybody having to remember it. Twelve is what this row has
// always drawn, so the layout never grows.
//
// A board with a LoRa radio has one more thing it can catch, a LoRaWAN
// operator's network, and the rule above gives it a column: LWAN, after the
// rest. Nothing folds it in -- it is neither a tracker, a camera nor an
// attack. A column with nothing in it is not drawn, so the row only grows
// while an operator is in earshot.
#if SQUACH_LORA
static const uint8_t LORA_COUNTER_TYPES = 1;
#else
static const uint8_t LORA_COUNTER_TYPES = 0;
#endif
static const uint8_t MAX_COUNTER_TYPES = FIXED_COUNTER_TYPES_N + 1 + LORA_COUNTER_TYPES;
static uint8_t activeCounterTypes(DetectionType* out) {
    uint8_t n = 0;
    for (; n < FIXED_COUNTER_TYPES_N; n++) out[n] = FIXED_COUNTER_TYPES[n];
    if (mineColumn())                                       out[n++] = DetectionType::MINE;
    else if (Settings::typeEnabled(DetectionType::IBEACON)) out[n++] = DetectionType::IBEACON;
#if SQUACH_LORA
    out[n++] = DetectionType::LORAWAN;
#endif
    return n;
}
// Portrait (narrow) caps at 4 per row -- see the comment above. Landscape
// has plenty of width for the original 7-and-6 two-row split (that's
// exactly what this produces: 13 types / 2 rows), so row count is
// picked dynamically off the live orientation in uiClearTick() rather
// than fixed at compile time -- it changes every time the screen
// rotates, not just once per board.
static const uint8_t MAX_PER_ROW_PORTRAIT   = 4;
static const uint8_t COUNTER_ROWS_LANDSCAPE = 2;
// Three rows in portrait at eleven columns and at twelve alike, so turning
// beacons on never moves the counters up into Squachy's band.
// The LoRa column is left out of this sum on purpose: counting it would
// reserve a fourth row on every portrait LoRa board for the one day all
// thirteen are live at once, and Squachy would pay for it every other day.
static const uint8_t COUNTER_ROWS_PORTRAIT  =
    (FIXED_COUNTER_TYPES_N + 1 + MAX_PER_ROW_PORTRAIT - 1) / MAX_PER_ROW_PORTRAIT;  // ceil



static uint32_t s_mascotStepMs = 0;   // 0: not yet read from settings
void     uiMascotStepSet(uint32_t ms) { s_mascotStepMs = ms; }
uint32_t uiMascotStepMs()            { if (!s_mascotStepMs) s_mascotStepMs = 120; return s_mascotStepMs; }

bool uiMascotStep(uint32_t now, bool advance) {
    static uint32_t s_lastStep = 0;
    if (!advance) return false;
    if ((uint32_t)(now - s_lastStep) < uiMascotStepMs()) return false;
    s_lastStep = now;
    return true;
}

#include "ui_terminal.inc"

static bool s_fob = false;
void uiClearSetFob(bool on) { s_fob = on; }
// The Cardputer ADV with the EXT screen on: the built-in screen is the main
// screen's buttons, tiles and menu with no scene, and in the middle the
// counts and the hotkeys (Squachy is on the big one).
static bool s_infoOnly = false;
void uiClearInfoOnly(bool on) { s_infoOnly = on; }


void uiClearTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, bool advance, bool scanMenu) {
    int w = t.width();
    int h = t.height();
    // This boot's only: the rows the black box brought back were last boot's.
    {
        uint8_t n = 0;
        for (uint8_t i = 0; i < eng.logCount(); i++) {
            const Detection* d = eng.logAt(i);
            if (d && !d->restored) n++;
        }
        s_hitsThisBoot = n;
    }
    // Recomputed every tick, not cached per-board: rotating the screen
    // changes w/h live, and the counter layout should follow it rather
    // than staying stuck at whatever orientation was active at boot.
    bool landscape = w > h;
    // Two rows in landscape on every board, the 3.5" included. Stepping the
    // counters up to size 2 was tried and taken back out: thirteen types is
    // about 77 characters, which is 924 px at size 2 against a 480 px row, so
    // bigger digits could only be paid for with four rows instead of two --
    // and four bars of counters under the mascot is not what that screen is
    // for. The counters stay small and stay two lines.
    const uint8_t counterRows = landscape ? COUNTER_ROWS_LANDSCAPE : COUNTER_ROWS_PORTRAIT;

    Theme::ButtonBarGeom bar = Theme::computeButtonBar(w, h);
    // FOB MODE: no buttons, so the bar's rows belong to the scene. Pushing it
    // off the bottom moves everything that stands on it down to the floor.
    if (s_fob) bar.y = h + 2;
    const int lineH          = 14;
    const int countersTop    = bar.y - counterRows * lineH - 6;
    // The counter rows alone sit 9px lower than countersTop, and nothing
    // else does. Measured off a rendered landscape frame before any of
    // this: the headline's ink ended at row 172, the two counter rows ran
    // 180-186 and 194-200, and the button bar started at 214 -- so the
    // block sat 7px under the headline and 13px above the buttons, hugging
    // the text above it.
    //
    // Centring it in that slack was the first attempt and it was the wrong
    // one: 10px above and 10px below is balanced, and reads as belonging to
    // neither the headline nor the buttons. Low is better. The counters are
    // chrome, the same as the buttons are, so grouping the two into one
    // footer and leaving the headline up with Squachy says what goes with
    // what. 9 puts the last row's ink 4px off the button bar.
    //
    // Not further: 13 would touch the buttons. (The rows also have to land
    // inside the background's repaint or they smear; that runs to the bottom
    // of the screen now, so it no longer sets the limit.)
    //
    // Deliberately NOT folded into countersTop, which would look like the
    // tidier fix. That value is the floor of everything above it: the
    // headline is bottom-aligned to it, Squachy sizes himself against it,
    // the pet takes it as its band, and the background repaints to it.
    // Moving it would slide the headline down with the rows (leaving the
    // grouping exactly as muddled as before) and hand Squachy nine more
    // pixels of height -- which he cannot take: his waving arm already
    // reaches row 4, and growing him walks the hand off the top edge.
    //
    // Orientation-independent by construction. The last row's ink lands at
    // bar.y - 14 + this whatever counterRows is, so portrait's four rows
    // clear the buttons by the same 4px landscape's two do.
    const int counterTextTop = countersTop + 9;


    // ...which frees the rows it used to sit in, and Squachy takes them.
    //
    // His floor was countersTop, a number that stopped meaning anything to
    // him once the counters moved down into the footer: it is neither where
    // the text starts nor where the screen runs out. Two rows above the
    // counter ink is the real bottom of the space he has.
    //
    // He is sized from the band he is handed -- scale = charAvail /
    // BASE_HEIGHT -- so this is the whole of "make him bigger", and it is
    // bigger everywhere rather than per costume. His feet land on the new
    // floor for free; nothing else needs moving.
    //
    // The ceiling on this is his WAVING ARM, not his head. It reaches about
    // two rows above his crest scaled, and the crest is only 8 rows off the
    // top today, so there is far less room up there than the empty-looking
    // rows suggest. See the measurement in the commit that added this.
    // Where the pets stand: the line Squachy's feet used to land on, kept
    // when he moved down onto the buttons (asked for 2026-10-04).
    const int petFloor = counterTextTop - 2;

    const int titleBottom  = 16;

    // The counter tiles moved to a strip under the title bar, as many rows
    // tall as the most there can ever be, so Squachy's size never changes
    // as they come and go -- and he stands on the button bar's top line.
    // CLASSIC keeps it all where it was before v1.31.0: his band from the
    // title bar to the counters, which are at the bottom, with NEARBY over
    // his feet.
    const bool xp = Settings::detXp();
    // XP's tiles start a couple of rows from the very top, in the title
    // bar between its corner icons, the way a taskbar sits. Not when the
    // WATCHING / HUNTING pill is up -- that lives in the same middle of the
    // bar, so they drop under it, and Squachy gives up those rows while it
    // is set -- and never on the T-Watch, whose clock and badges are there.
    // The T-Deck's LORA pill lives in that middle too, whenever the radio is
    // on, so the tiles sit under it then (asked for 2026-10-13, always-on
    // 2026-10-15).
#if defined(TWATCH_S3)
    const bool tilesLow = true;
#else
    const bool tilesLow = eng.watchKind() != DetectionEngine::WatchKind::NONE ||
                          eng.huntKind()  != DetectionEngine::WatchKind::NONE
#if SQUACH_LORA && (defined(TDECK_PLUS) || defined(WIO_TRACKER_L2_PRO))
                          || Settings::loraListen() != 0   // the LORA pill is up whenever the radio is on (2026-10-15)
#endif
                          ;
#endif
    const int tilesTop      = tilesLow ? titleBottom + 2 : 2;
    // The 135-pixel boards may borrow a third row on a crowded day (see the
    // fit below); Squachy gives up that row's height only while it is used.
    static uint8_t s_tileRowsLast = 0;      // rows the tiles took last frame
    // ...or rather they did: their names took three rows of a 135-row screen
    // and left Squachy a sliver under his own bubble. There the tiles are
    // the colour and the count alone, in ONE row (asked for 2026-10-10);
    // selecting one still opens what it counts, which is where the name is.
    const bool miniTiles    = Theme::compact();
    // The tiles' own row height: twice the counters' on the large panels,
    // where every tile is drawn at double size (drawXpTile's k).
    // FONTS > XP TILES moves it between the two (Theme::xpTileScale()). Made
    // BIGGER than the panel draws them, they may take one more row; a day
    // too crowded for even that draws them at the panel's own size until
    // there are fewer kinds again (the fit below sets s_bigTilesFrom).
    static uint8_t s_bigTilesFrom = 0;      // kinds that did not fit big; 0 = none yet
    static int     s_bigTilesW = 0;         // ...on a panel this wide
    static uint8_t s_tileKindsLast = 0;     // kinds the tiles showed last frame
    const int tileNative    = Theme::large() ? 2 : 1;
    if (s_bigTilesW != w) { s_bigTilesFrom = 0; s_bigTilesW = w; }
    int tileWant            = Theme::xpTileScale();
    if (tileWant > tileNative && s_bigTilesFrom && s_tileKindsLast >= s_bigTilesFrom) tileWant = tileNative;
    const int tileK         = tileWant;
    const uint8_t extraRows = (!miniTiles && tileK > tileNative) ? 1 : 0;
    const uint8_t rowsKept  = miniTiles ? 1
                            : (extraRows && s_tileRowsLast > counterRows) ? s_tileRowsLast : counterRows;
    const int tileLineH     = lineH * tileK;
    const int bandTop       = xp ? tilesTop + rowsKept * tileLineH : titleBottom;
    const int squachyBottom = xp ? bar.y - 1 : counterTextTop - 2;
    // A panel far taller than it is wide -- the phone app's emulator, shaped
    // like the phone; no board is -- would hand him a band twice his usual
    // height, and he grows to fill whatever he is given, so he came out
    // enormous with his feet sunk behind the buttons. Above 8:5 his band stops
    // at nine tenths of the panel's width and the sky has the rest. Every real
    // panel is under 8:5, so none of this runs on a board.
    // On a panel that tall he also stands a fifth of the way up rather than on
    // the buttons: down there he was a small figure at the foot of a long empty
    // sky; up in the ground band he is standing in the scene. Picked from five
    // renders at 240x533 (sizes 110/90/75% of the width, on the buttons or raised).
    const bool tallPanel    = h * 5 > w * 8;
    const int sqFeet        = tallPanel ? h * 4 / 5 : squachyBottom;
    const int sqCap         = sqFeet - w * 9 / 10;
    const int sqTop         = (tallPanel && sqCap > bandTop) ? sqCap : bandTop;
    // Measured: feet ended 6 rows above the bar; CLASSIC never sank them.
    const int SQ_FOOT_SINK  = xp ? 6 : 0;

    // Background animation, the whole screen top to bottom -- style picked
    // from the settings menu. It used to stop just above the button bar and
    // leave a black strip under it; the buttons fill their own boxes, so the
    // animation runs on around and beneath them instead.
    // The counters get drawn over the band further down, so tell the
    // background where its usable floor really is before it places
    // anything that stands on the ground.
    // Two arguments now, because the counters no longer start where Squachy's
    // feet land. Cameos still stand level with him at countersTop; the
    // backgrounds that fill a bright ground band keep filling to where the
    // numbers actually begin, instead of stopping nine pixels short of them.
    Theme::setBackgroundFloor(squachyBottom, xp ? bar.y : counterTextTop);
    // From the very top of the screen, not from titleBottom. The title bar
    // used to own rows 0-15 and paint them every frame; with it gone they
    // belonged to nobody and kept whatever the previous frame left there.
    // Handing them to the background is also the point of removing the bar:
    // the animation now runs edge to edge behind the two corner buttons.
    //
    // Squachy is still told his band starts at titleBottom. He sizes himself
    // from the space he is given, so telling him about these rows would make
    // him a tenth bigger and move everything hanging off him.
    FrameProf::lap(FrameProf::CHROME);   // the counting and geometry above
    // TERMINAL MODE: the desktop of windows instead of the scene. Everything
    // that would have stood in the scene -- Squachy, the pets, the tiles,
    // the headline -- already stays out in this mode (see below).
    // The Cardputer's built-in screen with the EXT screen on shows neither.
    if (s_infoOnly)                   t.fillRect(0, 0, w, h, Theme::BG);
    else if (Settings::boringMode())  uiTerminalDraw(t, now, eng, titleBottom + 2, bar.y - 2);
    else                              Theme::drawActiveBackground(t, now, 0, h, eng, advance);
    Theme::clearBackgroundFloor();
    // December 1 to 26: snow, lights under the tiles, a drift at his feet.
    // Over the scene only, not TERMINAL MODE or the info-only screen.
    const bool december = !s_infoOnly && !Settings::boringMode() && December::active(now);
    if (december) December::back(t, now, w, bandTop, squachyBottom + 1);
    FrameProf::lap(FrameProf::BG);
    // The battery lamp, under everything that moves for the same reason as
    // the corner clock: a speech bubble that reaches up there covers it.
    drawBatteryGauge(t, now);
#if defined(TWATCH_S3)
    // Under everything that moves: see drawCornerClock().
    if (DrawBand::has(0, titleBottom)) s_cornerClockPillR = drawCornerClock(t, w);
    twatchGpsBadge(t);   // under the bubbles too
#if SQUACH_LORA
    twatchLoraBadge(t);
#endif
#endif
#if defined(CYD_GPS)
    if (DrawBand::has(0, titleBottom)) s_cornerClockPillR = drawGpsLabel(t, w);
#endif
#if SQUACH_LORA && (defined(TDECK_PLUS) || defined(WIO_TRACKER_L2_PRO))
    twatchLoraBadge(t);   // LORA n NEW, under the GPS label, under the bubbles
#endif
    // Everything from here that moves by the call, not by the clock, moves
    // on the mascot's clock. See uiMascotStep().
    const bool step = uiMascotStep(now, advance);
    FrameProf::lap(FrameProf::SQUACHY);
    if (!Settings::boringMode() && !s_infoOnly) {
        IdleEvents::tick(t, now, 0, bandTop, w, squachyBottom, step);
    }
    FrameProf::lap(FrameProf::IDLE);
    if (december) December::front(t, now, w, bandTop, squachyBottom + 1);

    // Whatever the background wants on top of the mascot. Right now
    // that is the werewolf's speech bubble: drawFire computes it but
    // deliberately does not paint it, because the background is drawn
    // before Squachy and the bubble was ending up behind him. Same
    // reasoning as ALL CLEAR below -- text is the one thing here that
    // cannot afford to be half-covered.
    Theme::drawBackgroundOverlay(t, now);

    // Title bar at the top
    if (DrawBand::has(0, titleBottom) && !s_fob) Theme::drawTitleBar(t, ">> SQUACHWATCH <<  SCANNING");

    // The watch/hunt indicator, in the title bar's empty middle. AFTER the bar
    // itself, which repaints that whole band -- see drawWatchPill()'s comment
    // for why the first attempt at this was invisible. Drawn in every mode,
    // whenever either target is set.
    {
        const bool watching = eng.watchKind() != DetectionEngine::WatchKind::NONE;
        const bool hunting  = eng.huntKind()  != DetectionEngine::WatchKind::NONE;
        // The flag goes inside the guard with the drawing it describes. Left
        // outside it, the pass that cannot reach the title bar would clear a
        // pill the other pass had just drawn, and it would stop being tappable.
        if (DrawBand::has(0, titleBottom)) {
            s_watchPillOn = false;
            // Right of the pill: the watch's corner clock, drawn earlier (see
            // drawCornerClock()); -1 elsewhere, the old fixed reserve.
            if (watching || hunting) drawWatchPill(t, w, watching, hunting, s_cornerClockPillR);
        }
    }

    // Is anything actually live right now? Not lifetime -- a camera seen an
    // hour ago is not something happening, and the counters decay for the
    // same reason.
    FrameProf::lap(FrameProf::CHROME);
    bool anyActive = false;
    for (uint8_t i = 0; i < (uint8_t)DetectionType::COUNT; i++) {
        if (eng.countByType((DetectionType)i) > 0) { anyActive = true; break; }
    }
    // ...and not only things you told it to ignore or snooze. Your own AirTag
    // and your own doorbell are counted -- the counters stay honest, as
    // IgnoreList promises -- but they are not news, and a headline that never
    // goes away because of them is one you stop reading (asked for
    // 2026-10-03, IGNORE first, then SNOOZE too: silenced() is both). A
    // deauth flood is an attack with no device of its own to ignore, so it
    // always counts. Looked up four times a second, not every frame: the log
    // is 64 rows, the ignore list 64 MACs and the snoozes 32.
    // The same pass says whether any of it is the serious kind -- trackers,
    // police kit, skimmers, attack tools -- which TH3 0N3's lenses run red
    // for. Doorbells and glasses are news, not Agents.
    // The same pass marks each type that has a device in range you have NOT
    // silenced: its tile is lit, and a tile whose only devices are your own
    // ignored ones is drawn dim.
    static bool s_serious = false;
    static uint32_t s_litMask = 0;
    if (anyActive) {
        static uint32_t s_unAt = 0;
        static bool     s_un   = true;
        if (!s_unAt || now - s_unAt >= 250) {
            s_unAt = now ? now : 1;
            s_un = eng.countByType(DetectionType::DEAUTH) > 0;
            s_serious = s_un;
            s_litMask = s_un ? (1u << (uint8_t)DetectionType::DEAUTH) : 0u;
            for (uint8_t i = 0; i < eng.logCount(); i++) {
                const Detection* d = eng.logAt(i);
                if (!d || !d->active || IgnoreList::silenced(d->mac)) continue;
                s_un = true;
                if ((uint8_t)d->type < 32) s_litMask |= 1u << (uint8_t)d->type;
                switch (d->type) {
                    case DetectionType::FLOCK:  case DetectionType::AXON:   case DetectionType::SKIMMER:
                    case DetectionType::RAVEN:  case DetectionType::ALPR:   case DetectionType::AIRTAG:
                    case DetectionType::SAMSUNG_TAG: case DetectionType::GOOGLE_TAG: case DetectionType::TILE:
                    case DetectionType::EVILTWIN:    case DetectionType::HACKER:
                    case DetectionType::MINE:
                        s_serious = true; break;
                    default: break;
                }
            }
        }
        anyActive = s_un;
    } else {
        s_serious = false;
        s_litMask = 0;
    }
    // Its ARRIVAL is the event, so the glitch fires on the edge rather than
    // on the state -- once, when the screen goes from nothing to something,
    // not again when a second detection joins the first. Level 3 is where
    // the shared burst adds a full-screen tear on top of the jitter and
    // dropout, which is the point: the headline does not fade in, it cuts
    // in badly, the way a signal does.
    //
    // triggerGlitchBurst drives the same burst drawBangersText already reads
    // from, so the headline glitches on its own with nothing else wired up.
    static bool s_wasActive = false;
    if (anyActive && !s_wasActive) Theme::triggerGlitchBurst(3);
    s_wasActive = anyActive;
    (void)s_serious;

    // XP has no headline: the counter tiles say the same thing and say WHAT,
    // and nothing is left painted over Squachy or the pet. CLASSIC keeps the
    // rainbow NEARBY cutting in over his feet whenever anything is live.
    s_nearbyOn = false;           // set again below only if it is drawn
    // LG, measured off a render: the painted band runs ty+4 to ty+32 at this
    // size, so 33 puts its last row HEADLINE_PAD above the counter text.
    static const Theme::BangersSize HEADLINE_SIZE = Theme::BangersSize::LG;
    static const int HEADLINE_H   = 33;
    static const int HEADLINE_PAD = 5;
    const int headlineTop = counterTextTop - HEADLINE_PAD - HEADLINE_H;
    if (!xp && !Settings::boringMode())
    if (anyActive && t.height() >= 200) {
        // The rainbow ALL CLEAR used to own. It was the good part and it was
        // wasted on the state you see least; now it runs on the state that
        // actually matters. Same hue-wash as Squachy's party-mode confetti.
        static const uint16_t RAINBOW[6] = {
            Theme::RED, Theme::AMBER, Theme::GREEN,
            Theme::CYAN, Theme::VAPOR_PURPLE, Theme::PINK
        };
        const float huePos = fmodf((float)now / 900.0f, 6.0f);
        const int i0 = (int)huePos % 6, i1 = (i0 + 1) % 6;
        const uint16_t col =
            Theme::blend(RAINBOW[i0], RAINBOW[i1], (uint16_t)((huePos - (int)huePos) * 255));
        // Not a status label any more. This row now appears BECAUSE an
        // event happened, so it reads as the event rather than describing
        // the screen's state -- the job a label like ACTIVE DETECTIONS was
        // doing twice, and less precisely than the counters underneath.
        //
        // One word because the subject was the vague half. SOMETHING'S
        // NEARBY said nothing the counters do not say better; NEARBY is the
        // half that carries the meaning, and dropping the other one is what
        // buys the bigger face above.
        const char* msg = "NEARBY";
        // 2px black outline: draw the same text at every offset in a
        // 5x5 grid around the real position (minus the center) in
        // black first, then the real color on top. A full grid, not
        // just a ring at radius 2, so there's no gap between the 1px
        // and 2px shells. The Bangers glyph renderer only paints ink
        // pixels (not a full opaque cell), so the offset passes land
        // as a clean outline rather than clobbering each other.
        static const int8_t OUTLINE_OFS[24][2] = {
            {-2,-2},{-1,-2},{0,-2},{1,-2},{2,-2},
            {-2,-1},{-1,-1},{0,-1},{1,-1},{2,-1},
            {-2, 0},{-1, 0},        {1, 0},{2, 0},
            {-2, 1},{-1, 1},{0, 1},{1, 1},{2, 1},
            {-2, 2},{-1, 2},{0, 2},{1, 2},{2, 2},
        };
        int tw = Theme::bangersTextWidth(msg, HEADLINE_SIZE);
        int ty = headlineTop;
        if (tw <= w - 8) {
            int tx = (w - tw) / 2;
            // One pass, not twenty-four: this was 14.8 ms of every frame.
            if (DrawBand::has(ty, ty + HEADLINE_H)) {
                Theme::drawBangersOutline(t, tx, ty, msg, Theme::BLACK, HEADLINE_SIZE, 2);
                Theme::drawBangersText(t, tx, ty, msg, col, HEADLINE_SIZE);
            }
            // Padded well past the ink: the word is only 33px tall and it is
            // pressed with a thumb, over a moving Squachy.
            s_nbX = (int16_t)(tx - 16); s_nbY = (int16_t)(ty - 10);
            s_nbW = (int16_t)(tw + 32); s_nbH = (int16_t)(HEADLINE_H + 20);
            s_nearbyOn = true;
        } else {
            // Kept as a guard, not because the current headline needs it:
            // NEARBY measures 90px in LG against the 232 a 240px portrait
            // screen leaves, so it clears by a factor of two and a half.
            // Bangers has no step below MD to fall back to the way the
            // built-in font does, so any future headline that outgrows the
            // narrow rotation drops to the built-in face rather than clip.
            t.setTextSize(2);
            int sw = t.textWidth(msg);
            int sx = (w - sw) / 2, sy = counterTextTop - HEADLINE_PAD - t.fontHeight(2);
            t.setTextColor(Theme::BLACK, Theme::BG);
            for (uint8_t i = 0; i < 24; i++) {
                t.setCursor(sx + OUTLINE_OFS[i][0], sy + OUTLINE_OFS[i][1]);
                t.print(msg);
            }
            t.setTextColor(col, Theme::BG);
            t.setCursor(sx, sy);
            t.print(msg);
            s_nbX = (int16_t)(sx - 16); s_nbY = (int16_t)(sy - 10);
            s_nbW = (int16_t)(sw + 32); s_nbH = (int16_t)(t.fontHeight() + 20);
            s_nearbyOn = true;
        }
    }
    FrameProf::lap(FrameProf::HEADLINE);

    // Counter lines above the buttons — all 13 detection types, split
    // across counterRows (2 in landscape, capped at 4/row in portrait
    // -- see the constants above) so a row never runs wide enough to
    // clip off a narrow portrait screen, while landscape still gets
    // the more compact two-row layout it has room for. Whole
    // label:count tokens only, so nothing ever breaks mid-word. No
    // flat clear here anymore — the background animation now fully
    // repaints this whole row every frame (it runs to the bottom of the
    // screen), the same "let the background do the erasing"
    // pattern already relied on for Squachy and the status line above.
    t.setTextSize(1);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setTextWrap(false);

    // Evenly balanced, not greedily packed (e.g. 4/4/4/1 in portrait)
    // -- a lone last row with a single item looked worse than several
    // similarly-sized rows does, and this still never exceeds the
    // per-orientation cap on any row.
    DetectionType counterTypes[MAX_COUNTER_TYPES];
    uint8_t counterN = activeCounterTypes(counterTypes);
    // TERMINAL MODE: COUNTS says this, in its own window.
    if (Settings::boringMode()) {
        s_tileN = 0;
        s_tileRowsLast = 0;
    } else if (!xp) {
        // CLASSIC: every type, zeroes and all, in balanced rows -- except on
        // a screen as small as the StickS3's, where there is no room for a
        // row of zeroes and only the types in range are shown.
        s_tileN = 0;
        if (t.height() < 200) {
            uint8_t kept = 0;
            for (uint8_t i = 0; i < counterN; i++)
                if (counterCount(eng, counterTypes[i]) > 0) counterTypes[kept++] = counterTypes[i];
            counterN = kept;
        }
        uint8_t base      = counterN / counterRows;
        uint8_t remainder = counterN % counterRows;
        uint8_t start = 0;
        for (uint8_t row = 0; row < counterRows; row++) {
            uint8_t n = base + (row < remainder ? 1 : 0);
            const int rowY = counterTextTop + row * lineH;
            // `start` advances either way: the rows share one list of types,
            // so a row that is not painted still hands the next one its place.
            if (DrawBand::has(rowY, rowY + lineH))
                drawCounterLine(t, w, rowY, eng, counterTypes + start, n);
            start += n;
        }
    } else {
        // Only the types with something in range, and none at all when it is
        // quiet: a row of zeroes was most of what this screen showed, and the
        // ones that matter were lost in it.
        {
            uint8_t kept = 0;
            for (uint8_t i = 0; i < counterN; i++)
                if (counterCount(eng, counterTypes[i]) > 0) counterTypes[kept++] = counterTypes[i];
            counterN = kept;
        }
        // As few rows as they fit in, sitting on the buttons; the space for the
        // most rows is still kept, so Squachy never changes size as things come
        // and go.
        const uint8_t perRowCap = landscape ? MAX_COUNTER_TYPES : MAX_PER_ROW_PORTRAIT;
        uint16_t tileW[MAX_COUNTER_TYPES];
        char     tileTxt[MAX_COUNTER_TYPES][14];
        for (uint8_t i = 0; i < counterN; i++) {
            if (miniTiles) snprintf(tileTxt[i], sizeof(tileTxt[i]), "%u", counterCount(eng, counterTypes[i]));
            else           snprintf(tileTxt[i], sizeof(tileTxt[i]), "%s %u", counterLabel(counterTypes[i]),
                                    counterCount(eng, counterTypes[i]));
            tileW[i] = (uint16_t)(((int)strlen(tileTxt[i]) * XP_ADV + 10 + XP_ICON_W) * tileK);
        }
        int tileGap = 4 * tileK, tilePad = 5 * tileK;
        uint8_t rowsUsed = 0;
        // A row that reaches into the title bar's icon band keeps between the
        // corner icons: the menu on the left, rotate (and the lock, when the
        // PIN is on) on the right. Centred, so the same margin both sides.
        const int iconMargin = (Theme::TITLE_ICON_W + (Security::enabled() ? 26 : 0) > Theme::TITLE_ICON_W
                                    ? Theme::TITLE_ICON_W + (Security::enabled() ? 26 : 0)
                                    : Theme::TITLE_ICON_W) + 3
#if defined(CYD_GPS)
                               + (gpsLabelShown() ? gpsLabelW() + 2 : 0)   // the GPS label, left of the icons
#endif
                               ;
        auto rowRoom = [&](uint8_t row) {
            const int top = tilesTop + row * tileLineH;
            return top < Theme::TITLE_ICON_BAND_H ? w - 2 * iconMargin : w - 8;
        };
        // Tighter tiles, once, if a crowded day will not fit the rows there are.
        for (uint8_t pass = 0; pass < 2 && counterN && !rowsUsed; pass++) {
        if (pass == 1) {
            tileGap = 2 * tileK; tilePad = 2 * tileK;
            for (uint8_t i = 0; i < counterN; i++) tileW[i] -= 6 * tileK;
        }
        for (uint8_t r = 1; r <= (miniTiles ? 1 : counterRows + extraRows); r++) {
            const uint8_t bse = counterN / r, rem = counterN % r;
            bool fits = true;
            uint8_t st = 0;
            for (uint8_t row = 0; row < r && fits; row++) {
                const uint8_t n = bse + (row < rem ? 1 : 0);
                int rw = 0;
                for (uint8_t k = 0; k < n; k++) rw += tileW[st + k] + (k ? tileGap : 0);
                if (n > perRowCap || rw > rowRoom(row)) fits = false;
                st += n;
            }
            if (fits) { rowsUsed = r; break; }
        }
        }
        // One row of mini tiles that still will not fit: as many as do, the
        // last of them saying how many more there are.
        if (miniTiles && counterN && !rowsUsed) {
            rowsUsed = 1;
            uint8_t keep = counterN;
            while (keep > 1) {
                char more[8];
                snprintf(more, sizeof more, "+%u", (unsigned)(counterN - keep + 1));
                const int moreW = (int)strlen(more) * XP_ADV + 10 + XP_ICON_W - 6;
                int rw = moreW;
                for (uint8_t k = 0; k + 1 < keep; k++) rw += tileW[k] + tileGap;
                if (rw <= rowRoom(0)) {
                    snprintf(tileTxt[keep - 1], sizeof tileTxt[keep - 1], "%s", more);
                    tileW[keep - 1] = (uint16_t)moreW;
                    break;
                }
                keep--;
            }
            counterN = keep;
        }
        // Bigger than the panel's own and still no fit: back to its own size
        // from the next frame, for as long as there are this many kinds.
        if (counterN && !rowsUsed && tileK > tileNative) s_bigTilesFrom = counterN;
        else if (s_bigTilesFrom && counterN < s_bigTilesFrom) s_bigTilesFrom = 0;
        s_tileKindsLast = counterN;
        if (counterN && !rowsUsed) rowsUsed = counterRows + extraRows;
        s_tileRowsLast = rowsUsed;
        // A kind that has just turned up flashes orange for a few seconds, the
        // way an XP taskbar button asks for you.
        static uint32_t s_tileSince[(uint8_t)DetectionType::COUNT] = {};
        {
            bool live[(uint8_t)DetectionType::COUNT] = {};
            for (uint8_t i = 0; i < counterN; i++) live[(uint8_t)counterTypes[i]] = true;
            for (uint8_t i = 0; i < (uint8_t)DetectionType::COUNT; i++) {
                if (!live[i]) s_tileSince[i] = 0;
                else if (!s_tileSince[i]) s_tileSince[i] = now ? now : 1;
            }
        }
        s_tileN = 0;
        int bX = 0, bY = 0, bW = 0, bH = 0;
        const bool bub = false; (void)bX; (void)bY; (void)bW; (void)bH;
        if (counterN) {
            const uint8_t bse = counterN / rowsUsed, rem = counterN % rowsUsed;
            uint8_t st = 0;
            for (uint8_t row = 0; row < rowsUsed; row++) {
                const uint8_t n = bse + (row < rem ? 1 : 0);
                const int rowY = tilesTop + 2 + row * tileLineH;
                int rw = 0;
                for (uint8_t k = 0; k < n; k++) rw += tileW[st + k] + (k ? tileGap : 0);
                int x = (w - rw) / 2;
                const bool paint = DrawBand::has(rowY - 2, rowY + tileLineH);
                for (uint8_t k = 0; k < n; k++) {
                    const uint8_t i = st + k;
                    const DetectionType ty = counterTypes[i];
                    bool lit = false;
                    for (uint8_t d = 0; d < (uint8_t)DetectionType::COUNT && d < 32; d++)
                        if ((s_litMask & (1u << d)) && uiClearColumnHolds(ty, (DetectionType)d)) { lit = true; break; }
                    const int ty0 = rowY - 2, th = 12 * tileK;
                    // A tile under his speech bubble waits for it to go: the
                    // bubble is the one that has something to say right now.
                    const bool underBubble = bub && x < bX + bW && x + tileW[i] > bX && ty0 < bY + bH && ty0 + th > bY;
                    if (paint && !underBubble) {
                        // Lit is XP blue; just arrived flashes orange; only your
                        // own ignored or snoozed things are a greyed-out slate.
                        const uint32_t since = s_tileSince[(uint8_t)ty];
                        const bool flash = lit && since && now - since < 3000 && ((now - since) / 500) % 2 == 0;
                        // The "+N" tile stands for several kinds: grey, not one of their colours.
                        drawXpTile(t, x, ty0, tileW[i], th, tileTxt[i],
                                   (miniTiles && tileTxt[i][0] == '+') ? (uint16_t)0x8410 : Theme::colorFor(ty),
                                   flash ? 1 : (lit ? 0 : 2), tilePad, tileK);
                    }
                    if (s_tileN < TILE_MAX) s_tiles[s_tileN++] = { (int16_t)x, (int16_t)ty0, (int16_t)tileW[i], (int16_t)th, ty };
                    x += tileW[i] + tileGap;
                }
                st += n;
            }
        }
    }

    if (s_infoOnly) {
        const int top = (s_tileRowsLast ? tilesTop + s_tileRowsLast * tileLineH : 18) + 6;
        int y = top;
        t.setTextFont(1); t.setTextSize(1); t.setTextWrap(false);
        t.setTextColor(Theme::AMBER, Theme::BG);
        t.setCursor(6, y); t.print("SQUACHY IS ON THE BIG SCREEN"); y += 13;
        char line[48];
        snprintf(line, sizeof line, "Seen this boot: %u   In the log: %u",
                 (unsigned)s_hitsThisBoot, (unsigned)eng.logCount());
        t.setTextColor(Theme::WHITE, Theme::BG);
        t.setCursor(6, y); t.print(line); y += 13;
#if defined(CARDPUTER_ADV) && defined(CYD_GPS)
        if (Wardrive::enabled()) {
            char st[24];
            Gnss::status(now, st, sizeof st);
            const bool logging = Wardrive::sdState(now) == Wardrive::SdState::LOGGING;
            if (Wardrive::sdState(now) == Wardrive::SdState::NO_CARD) snprintf(st, sizeof st, "NO CARD");
            snprintf(line, sizeof line, "WARDRIVE %s  rows %lu", st, (unsigned long)Wardrive::written());
            t.setTextColor(logging ? Theme::GREEN : Theme::AMBER, Theme::BG);
            t.setCursor(6, y); t.print(line); y += 13;
        }
#endif
        y += 3;
        static const char* const KEYS[] = {
            "S scan   L log   D desk   B background",
            "E turns the EXT screen off",
            "ESC back   arrows move   ENTER press",
        };
        t.setTextColor(Theme::CYAN, Theme::BG);
        for (const char* k : KEYS) {
            if (y + 8 > bar.y - 3) break;
            t.setCursor(6, y); t.print(k); y += 11;
        }
    }

    // Soft buttons, straight over the background: it repaints the whole
    // strip under them every frame, margins and gaps included. Each
    // button fills its own box, so the labels stay on a dark ground.
    if (DrawBand::has(bar.y, bar.y + bar.h) && !s_fob)
        Theme::drawButtonBar(t, ButtonId::NONE,
                             scanMenu ? Theme::ButtonBarMode::SCAN_PICKER : Theme::ButtonBarMode::MAIN);
}
