// SquachWatch-CYD — raw WiFi packet sniffer screen implementation
#include "ui_rawsniff.h"
#include "ui_scroll.h"
#include "theme.h"
#include "settings.h"
#include "detection.h"
#include <Arduino.h>
#include <string.h>

static int g_scroll = 0;
static int g_hexScroll = 0;
static int g_fscroll = 0;
static bool s_detail = false;
static DetectionEngine::RawSniffPacket s_sel;
static uint32_t s_selNo = 0;

static const int TITLE_BOTTOM = 16;

// ---- sort / filter state ----------------------------------------------------
enum class SniffSort : uint8_t { NEWEST, RSSI, CHANNEL, TYPE };
enum class SniffFilter : uint8_t { ALL, MGMT, CTRL, DATA, BEACON, PROBE, COUNT };
static SniffSort s_sort = SniffSort::NEWEST;
static SniffFilter s_filter = SniffFilter::ALL;

const char* uiRawSniffSortName() {
    switch (s_sort) {
        case SniffSort::RSSI:    return "RSSI";
        case SniffSort::CHANNEL: return "CHANNEL";
        case SniffSort::TYPE:    return "TYPE";
        default:                 return "NEWEST";
    }
}

const char* uiRawSniffFilterName() {
    switch (s_filter) {
        case SniffFilter::MGMT:   return "MGMT";
        case SniffFilter::CTRL:   return "CTRL";
        case SniffFilter::DATA:   return "DATA";
        case SniffFilter::BEACON: return "BEACON";
        case SniffFilter::PROBE:  return "PROBE";
        default:                  return "ALL";
    }
}

void uiRawSniffCycleSort() {
    switch (s_sort) {
        case SniffSort::NEWEST:  s_sort = SniffSort::RSSI;    break;
        case SniffSort::RSSI:    s_sort = SniffSort::CHANNEL; break;
        case SniffSort::CHANNEL: s_sort = SniffSort::TYPE;    break;
        default:                 s_sort = SniffSort::NEWEST;  break;
    }
    g_scroll = 0;
}

void uiRawSniffFilterSelectIndex(int option) {
    if (option < 0 || option >= (int)SniffFilter::COUNT) return;
    s_filter = (SniffFilter)option;
    g_scroll = 0;
    g_fscroll = 0;
}

// ---- layout -----------------------------------------------------------------
static int stripH() { return Theme::compact() ? 13 : 17; }
static int listTopY() { return TITLE_BOTTOM + stripH() + 2; }
static int footerH() { return 11; }
static int listBottomY(int screenW, int screenH) {
    return Theme::computeButtonBar(screenW, screenH).y - 4;
}
static int rowsBottomY(int screenW, int screenH) {
    return listBottomY(screenW, screenH) - footerH();
}
static int rowHeight() { return Theme::compact() ? 13 : 15; }

static void bottomRects(int screenW, int screenH, int& bx, int& by, int& bw, int& bh,
                        int& cx, int& cy, int& cw, int& ch) {
    Theme::ButtonBarGeom g = Theme::computeButtonBar(screenW, screenH);
    const int margin = 8, gap = 8;
    bw = (screenW - 2 * margin - gap) / 2;
    bx = margin; by = g.y; bh = g.h;
    cw = bw; cx = bx + bw + gap; cy = g.y; ch = g.h;
}

static void drawBottomBar(TFT_eSPI& t, int w, int h) {
    int bx, by, bw, bh, cx, cy, cw, ch;
    bottomRects(w, h, bx, by, bw, bh, cx, cy, cw, ch);
    Theme::drawButton(t, bx, by, bw, bh, "[ BACK ]", false);
    Theme::drawButton(t, cx, cy, cw, ch, "[ CLEAR ]", false);
}

// Packet type / SSID description, Wireshark-style info column.
static void describe(const DetectionEngine::RawSniffPacket& p, char* out, size_t n) {
    if (p.len < 2) { snprintf(out, n, "SHORT"); return; }
    const uint8_t fc0 = p.data[0];
    const uint8_t type = (fc0 & 0x0C) >> 2;
    const uint8_t subtype = (fc0 & 0xF0) >> 4;
    const char* name = "802.11";
    if (type == 0) {
        switch (subtype) {
            case 0:  name = "ASSOC REQ"; break;
            case 1:  name = "ASSOC RESP"; break;
            case 2:  name = "REASSOC REQ"; break;
            case 3:  name = "REASSOC RESP"; break;
            case 4:  name = "PROBE REQ"; break;
            case 5:  name = "PROBE RESP"; break;
            case 8:  name = "BEACON"; break;
            case 10: name = "DISASSOC"; break;
            case 11: name = "AUTH"; break;
            case 12: name = "DEAUTH"; break;
            case 13: name = "ACTION"; break;
            default: name = "MGMT"; break;
        }
    } else if (type == 1) {
        switch (subtype) {
            case 8:  name = "BAR"; break;
            case 9:  name = "BA"; break;
            case 10: name = "PS-POLL"; break;
            case 11: name = "RTS"; break;
            case 12: name = "CTS"; break;
            case 13: name = "ACK"; break;
            case 14: name = "CF-END"; break;
            default: name = "CTRL"; break;
        }
    } else if (type == 2) {
        if (subtype == 8) name = "QOS DATA";
        else if ((subtype & 0x04) && p.len > 24) name = "NULL DATA";
        else name = "DATA";
    }
    if (type == 0 && (subtype == 8 || subtype == 5) && p.len > 36) {
        // Beacon / probe response: SSID is tag 0 of the information elements.
        const uint8_t* ies = p.data + 36;
        const int ieLen = (int)p.len - 36;
        char ssid[34];
        ssid[0] = 0;
        for (int i = 0; i + 1 < ieLen; ) {
            const uint8_t tag = ies[i], len = ies[i + 1];
            if (i + 2 + len > ieLen) break;
            if (tag == 0 && len <= 32) {
                int k = 0;
                for (; k < len; k++) {
                    const uint8_t c = ies[i + 2 + k];
                    ssid[k] = (c >= 32 && c < 127) ? (char)c : '.';
                }
                ssid[k] = 0;
                break;
            }
            i += 2 + len;
        }
        if (ssid[0]) snprintf(out, n, "%s  %s", name, ssid);
        else         snprintf(out, n, "%s", name);
        return;
    }
    snprintf(out, n, "%s", name);
}

// ---- filter / sort order ----------------------------------------------------
static uint8_t frameType(const DetectionEngine::RawSniffPacket& p) {
    return p.len >= 2 ? (uint8_t)((p.data[0] & 0x0C) >> 2) : 3;
}
static uint8_t frameSubtype(const DetectionEngine::RawSniffPacket& p) {
    return p.len >= 2 ? (uint8_t)((p.data[0] & 0xF0) >> 4) : 0;
}

static bool filterMatches(const DetectionEngine::RawSniffPacket& p) {
    const uint8_t type = frameType(p), sub = frameSubtype(p);
    switch (s_filter) {
        case SniffFilter::MGMT:   return type == 0;
        case SniffFilter::CTRL:   return type == 1;
        case SniffFilter::DATA:   return type == 2;
        case SniffFilter::BEACON: return type == 0 && sub == 8;
        case SniffFilter::PROBE:  return type == 0 && (sub == 4 || sub == 5);
        default:                  return true;
    }
}

static bool sortBefore(const DetectionEngine::RawSniffPacket& a, uint8_t ai,
                       const DetectionEngine::RawSniffPacket& b, uint8_t bi) {
    switch (s_sort) {
        case SniffSort::RSSI:
            if (a.rssi != b.rssi) return a.rssi > b.rssi;
            break;
        case SniffSort::CHANNEL:
            if (a.channel != b.channel) return a.channel < b.channel;
            break;
        case SniffSort::TYPE: {
            const int ka = (int)frameType(a) * 16 + frameSubtype(a);
            const int kb = (int)frameType(b) * 16 + frameSubtype(b);
            if (ka != kb) return ka < kb;
            break;
        }
        default:
            break;
    }
    return ai < bi;   // newest first tie-break
}

// Ring indices (0 = newest) that pass the filter, in the current sort order.
static uint8_t buildOrder(const DetectionEngine& eng, uint8_t* out) {
    const uint8_t n = eng.rawSniffCount();
    uint8_t c = 0;
    for (uint8_t i = 0; i < n && c < DetectionEngine::RAW_SNIFF_CAP; i++) {
        const DetectionEngine::RawSniffPacket* p = eng.rawSniffPacket(i);
        if (p && filterMatches(*p)) out[c++] = i;
    }
    for (uint8_t i = 1; i < c; i++) {
        const uint8_t key = out[i];
        const DetectionEngine::RawSniffPacket* kp = eng.rawSniffPacket(key);
        if (!kp) continue;
        uint8_t j = i;
        while (j > 0) {
            const DetectionEngine::RawSniffPacket* pp = eng.rawSniffPacket(out[j - 1]);
            if (!pp || !sortBefore(*kp, key, *pp, out[j - 1])) break;
            out[j] = out[j - 1];
            j--;
        }
        out[j] = key;
    }
    return c;
}

// ---- filter panel -----------------------------------------------------------
static void filterPanelRects(TFT_eSPI& t, int w, int h, int& px, int& py,
                             int& pw, int& ph, int& rowH) {
    (void)t;
    rowH = Theme::compact() ? 13 : 17;
    pw = w - 16;
    if (pw > 240) pw = 240;
    ph = 16 + UI_RAWSNIFF_FILTER_N * rowH + 8;
    if (ph > h - 8) ph = h - 8;
    px = (w - pw) / 2;
    py = (h - ph) / 2;
}

static int filterVisibleRows(TFT_eSPI& t, int h, int& top, int& bottom) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, t.width(), h, px, py, pw, ph, rowH);
    top = py + 16;
    bottom = py + ph - 4;
    int v = (bottom - top) / rowH;
    if (v < 1) v = 1;
    return v;
}

bool uiRawSniffFilterPanelHit(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, screenW, screenH, px, py, pw, ph, rowH);
    return x >= px && x <= px + pw && y >= py && y <= py + ph;
}

int uiRawSniffFilterHit(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, screenW, screenH, px, py, pw, ph, rowH);
    int top, bottom;
    const int vis = filterVisibleRows(t, screenH, top, bottom);
    if (x < px || x > px + pw || y < top || y >= bottom) return -1;
    int most = UI_RAWSNIFF_FILTER_N - vis;
    if (most < 0) most = 0;
    if (g_fscroll > most) g_fscroll = most;
    if (g_fscroll < 0) g_fscroll = 0;
    const int row = g_fscroll + (y - top) / rowH;
    return row >= 0 && row < UI_RAWSNIFF_FILTER_N ? row : -1;
}

void uiRawSniffFilterScroll(int delta) {
    g_fscroll += delta;
    if (g_fscroll < 0) g_fscroll = 0;
}

static void drawFilterPanel(TFT_eSPI& t, int w, int h) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, w, h, px, py, pw, ph, rowH);
    int top, bottom;
    const int vis = filterVisibleRows(t, h, top, bottom);
    int most = UI_RAWSNIFF_FILTER_N - vis;
    if (most < 0) most = 0;
    if (g_fscroll > most) g_fscroll = most;
    if (g_fscroll < 0) g_fscroll = 0;

    t.fillRoundRect(px, py, pw, ph, 6, Theme::BG);
    t.drawRoundRect(px, py, pw, ph, 6, Theme::PURPLE);
    t.setTextWrap(false);
    t.setTextSize(1);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(px + 8, py + 4);
    t.print("SNIFF FILTER");
    const char* hint = "TAP ONE";
    const int hx = px + pw - t.textWidth(hint) - 6;
    if (hx > px + 8 + t.textWidth("SNIFF FILTER") + 4) {
        t.setTextColor(Theme::W95_SHADOW, Theme::BG);
        t.setCursor(hx, py + 4);
        t.print(hint);
    }
    t.drawFastHLine(px + 4, py + 15, pw - 8, Theme::PURPLE);

    const int active = (int)s_filter;
    for (int i = 0; i < vis; i++) {
        const int opt = g_fscroll + i;
        if (opt >= UI_RAWSNIFF_FILTER_N) break;
        const int ry = top + i * rowH;
        const char* lbl = "ALL";
        switch ((SniffFilter)opt) {
            case SniffFilter::MGMT:   lbl = "MGMT";   break;
            case SniffFilter::CTRL:   lbl = "CTRL";   break;
            case SniffFilter::DATA:   lbl = "DATA";   break;
            case SniffFilter::BEACON: lbl = "BEACON"; break;
            case SniffFilter::PROBE:  lbl = "PROBE";  break;
            default:                  lbl = "ALL";    break;
        }
        const bool on = opt == active;
        if (on) {
            t.fillRect(px + 4, ry, pw - 8 - 10, rowH - 1, Theme::PURPLE);
            t.setTextColor(Theme::WHITE, Theme::PURPLE);
        } else {
            t.setTextColor(Theme::AMBER, Theme::BG);
        }
        t.setCursor(px + 10, ry + (rowH - t.fontHeight()) / 2 + 1);
        t.print(lbl);
    }
    if (most > 0) {
        const int sx = px + pw - 9, bh = bottom - top;
        t.drawFastVLine(sx, top, bh, Theme::PURPLE);
        int th = bh * vis / UI_RAWSNIFF_FILTER_N;
        if (th < 10) th = 10;
        const int ty = top + (bh - th) * g_fscroll / most;
        t.fillRect(sx - 1, ty, 3, th, Theme::CYAN);
    }
}

// ---- strip under the title bar ---------------------------------------------
static void drawStrip(TFT_eSPI& t, int w) {
    const int sy = TITLE_BOTTOM, sh = stripH();
    // Leave the top-left corner icons (they reach to y=20) untouched.
    t.fillRect(32, sy, w - 32, sh, Theme::BG);
    t.drawFastHLine(32, sy + sh - 1, w - 32, Theme::PURPLE);
    t.drawFastVLine(w / 2, sy + 2, sh - 4, Theme::W95_SHADOW);
    t.setTextWrap(false);
    t.setTextSize(1);
    const int ty = sy + (sh - t.fontHeight()) / 2;

    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(34, ty);
    t.print("SORT:");
    t.setTextColor(Theme::WHITE, Theme::BG);
    t.print(uiRawSniffSortName());
    const int arrowX = w / 2 - 8;
    if (arrowX > 34 + t.textWidth("SORT:") + t.textWidth(uiRawSniffSortName()) + 2) {
        t.setTextColor(Theme::VAPOR_PINK, Theme::BG);
        t.setCursor(arrowX, ty);
        t.print(">");
    }

    const int fx = w / 2 + 4;
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(fx, ty);
    t.print("FILTER:");
    t.setTextColor(s_filter == SniffFilter::ALL ? Theme::WHITE : Theme::AMBER, Theme::BG);
    t.print(uiRawSniffFilterName());
    const int fax = w - 8;
    if (fax > fx + t.textWidth("FILTER:") + t.textWidth(uiRawSniffFilterName()) + 2) {
        t.setTextColor(Theme::VAPOR_PINK, Theme::BG);
        t.setCursor(fax, ty);
        t.print(">");
    }
}

static void drawScrollbar(TFT_eSPI& t, int w, int top, int bodyH, int count, int visible) {
    if (count <= visible || visible <= 0 || bodyH <= 0) return;
    const int bw = 8;
    const int bx = w - bw - 4;
    t.fillRect(bx, top, bw, bodyH, Theme::W95_SHADOW);
    t.drawRect(bx, top, bw, bodyH, Theme::PURPLE);
    int most = count - visible + 2;
    if (most < 0) most = 0;
    int th = bodyH * visible / count;
    if (th < 16) th = 16;
    if (th > bodyH) th = bodyH;
    int off = g_scroll;
    if (off > most) off = most;
    if (off < 0) off = 0;
    const int ty = top + (most > 0 ? (bodyH - th) * off / most : 0);
    t.fillRect(bx + 1, ty + 1, bw - 2, th - 2, Theme::CYAN);
    t.drawRect(bx, ty, bw, th, Theme::WHITE);
}

// ---- list -------------------------------------------------------------------
static void drawList(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, int w, int h) {
    (void)now;
    const int listTop = listTopY();
    const int listBottom = listBottomY(w, h);
    const int rowsBottom = rowsBottomY(w, h);
    const int rowH = rowHeight();
    const int bodyH = rowsBottom - listTop;

    Theme::drawTitleBar(t, ">> WIFI SNIFF <<");
    t.setTextWrap(false);
    t.setTextSize(1);
    char head[48];
    const uint8_t n = eng.rawSniffCount();
    snprintf(head, sizeof head, ">> WIFI SNIFF   %lu PKTS   %u HELD", (unsigned long)eng.rawSniffTotal(), (unsigned)n);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(34, 4);
    t.print(head);
    t.drawFastHLine(0, TITLE_BOTTOM, w, Theme::PURPLE);
    drawStrip(t, w);

    uint8_t ord[DetectionEngine::RAW_SNIFF_CAP];
    const uint8_t count = buildOrder(eng, ord);

    if (n == 0) {
        t.setTextSize(2);
        const char* msg = "WAITING FOR FRAMES";
        const int mw = t.textWidth(msg);
        t.setTextColor(Theme::GREEN, Theme::BG);
        t.setCursor((w - mw) / 2, listTop + bodyH / 2 - 10);
        t.print(msg);
        t.setTextSize(1);
        return;
    }

    const int maxRows = bodyH / rowH;
    if (maxRows > 0) uiClampScroll(g_scroll, count, bodyH, rowH);

    if (count == 0) {
        t.setTextSize(2);
        const char* msg = "NO MATCHING PACKETS";
        while (msg[0] && t.textWidth(msg) > w - 16) msg++;
        t.setTextColor(Theme::AMBER, Theme::BG);
        t.setCursor((w - t.textWidth(msg)) / 2, listTop + bodyH / 2 - 10);
        t.print(msg);
        t.setTextSize(1);
    } else if (maxRows > 0) {
        for (int i = 0; i < maxRows && g_scroll + i < count; i++) {
            const int idx = ord[g_scroll + i];
            const DetectionEngine::RawSniffPacket* p = eng.rawSniffPacket((uint8_t)idx);
            if (!p) break;
            const int y = listTop + i * rowH;
            if (i & 1) t.fillRect(0, y, w - 14, rowH, Theme::W95_SHADOW);
            char desc[44], line[96];
            describe(*p, desc, sizeof desc);
            snprintf(line, sizeof line, "#%lu CH%-2u %4ddBm %3uB %s",
                     (unsigned long)(eng.rawSniffTotal() - idx), (unsigned)p->channel,
                     (int)p->rssi, (unsigned)p->len, desc);
            const uint16_t col = p->channel > 14 ? Theme::VAPOR_PINK : Theme::WHITE;
            t.setTextColor(col, (i & 1) ? Theme::W95_SHADOW : Theme::BG);
            t.setCursor(4, y + 2);
            t.print(line);
        }

        // Wide draggable scrollbar (same lane as LOG).
        drawScrollbar(t, w, listTop, bodyH, count, maxRows);
    }

    // Footer hint in its own band below the rows, above the buttons.
    const int fy = rowsBottom + 1;
    t.drawFastHLine(0, rowsBottom, w, Theme::W95_SHADOW);
    t.setTextColor(Theme::W95_SHADOW, Theme::BG);
    t.setCursor(4, fy);
    const char* hint = "TAP PACKET FOR HEX / TEXT";
    if (t.textWidth(hint) + 8 + t.textWidth("00-00 OF 00") < w - 4) {
        t.print(hint);
    } else {
        t.print("TAP PACKET FOR HEX");
    }
    char range[24];
    const int last = g_scroll + maxRows < (int)count ? g_scroll + maxRows : (int)count;
    if (count) snprintf(range, sizeof range, "%d-%d OF %u", g_scroll + 1, last, (unsigned)count);
    else       snprintf(range, sizeof range, "0 OF 0");
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(w - t.textWidth(range) - 4, fy);
    t.print(range);
    (void)listBottom;
}

static void drawDetail(TFT_eSPI& t, int w, int h) {
    const int barY = Theme::computeButtonBar(w, h).y;
    Theme::drawTitleBar(t, ">> PACKET <<");
    t.setTextWrap(false);
    t.setTextSize(1);

    // Header: packet identity and description.
    char desc[44], line[64];
    describe(s_sel, desc, sizeof desc);
    snprintf(line, sizeof line, "PKT #%lu  CH%u  %ddBm  %uB", (unsigned long)s_selNo,
             (unsigned)s_sel.channel, (int)s_sel.rssi, (unsigned)s_sel.len);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(34, 4);
    t.print(line);
    t.drawFastHLine(0, TITLE_BOTTOM, w, Theme::PURPLE);
    t.setTextColor(Theme::AMBER, Theme::BG);
    t.setCursor(4, TITLE_BOTTOM + 3);
    t.print(desc);

    // Hex + ASCII dump, 8 bytes a line.
    const int bodyTop = TITLE_BOTTOM + 14;
    const int bodyBottom = barY - 4;
    const int lineH = Theme::compact() ? 9 : 10;
    const int maxLines = (bodyBottom - bodyTop) / lineH;
    const int totalLines = (s_sel.len + 7) / 8;
    if (g_hexScroll < 0) g_hexScroll = 0;
    if (g_hexScroll > totalLines - maxLines) g_hexScroll = totalLines - maxLines;
    if (g_hexScroll < 0) g_hexScroll = 0;

    for (int i = 0; i < maxLines; i++) {
        const int ln = g_hexScroll + i;
        if (ln >= totalLines) break;
        const int off = ln * 8;
        const int y = bodyTop + i * lineH;
        char hex[64], asc[12];
        int hp = snprintf(hex, sizeof hex, "%04X  ", (unsigned)off);
        int ap = 0;
        for (int k = 0; k < 8; k++) {
            const int at = off + k;
            if (at < s_sel.len) {
                const uint8_t b = s_sel.data[at];
                hp += snprintf(hex + hp, sizeof hex - hp, "%02X ", (unsigned)b);
                asc[ap++] = (b >= 32 && b < 127) ? (char)b : '.';
            } else {
                hp += snprintf(hex + hp, sizeof hex - hp, "   ");
            }
        }
        hp += snprintf(hex + hp, sizeof hex - hp, " |");
        hex[hp] = 0;
        asc[ap] = 0;
        t.setTextColor(Theme::W95_SHADOW, Theme::BG);
        t.setCursor(4, y);
        t.print(hex);
        t.setTextColor(Theme::GREEN, Theme::BG);
        t.setCursor(4 + t.textWidth("0000  ") + 8 * t.textWidth("00 ") + t.textWidth(" |"), y);
        t.print(asc);
    }

    // Scrollbar for long packets.
    if (totalLines > maxLines) {
        const int bx = w - 12, bw = 8;
        const int bh = bodyBottom - bodyTop;
        t.fillRect(bx, bodyTop, bw, bh, Theme::W95_SHADOW);
        t.drawRect(bx, bodyTop, bw, bh, Theme::PURPLE);
        int th = bh * maxLines / totalLines;
        if (th < 12) th = 12;
        const int ty = bodyTop + (bh - th) * g_hexScroll / (totalLines - maxLines);
        t.fillRect(bx + 1, ty + 1, bw - 2, th - 2, Theme::CYAN);
    }
}

void uiRawSniffInit(TFT_eSPI& t) {
    g_scroll = 0;
    g_hexScroll = 0;
    g_fscroll = 0;
    s_detail = false;
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

void uiRawSniffCloseDetail() {
    s_detail = false;
    g_hexScroll = 0;
}

bool uiRawSniffDetail() { return s_detail; }

void uiRawSniffScroll(int delta) {
    if (s_detail) {
        g_hexScroll += delta;
        if (g_hexScroll < 0) g_hexScroll = 0;
    } else {
        g_scroll += delta;
        if (g_scroll < 0) g_scroll = 0;
    }
}

bool uiRawSniffScrollbarHit(TFT_eSPI& t, int x, int y, int screenW, int screenH,
                            const DetectionEngine& eng) {
    (void)t;
    if (s_detail) return false;
    const int top = listTopY(), bottom = rowsBottomY(screenW, screenH);
    if (x < screenW - 16 || x >= screenW) return false;
    if (y < top || y >= bottom) return false;
    const int visible = (bottom - top) / rowHeight();
    uint8_t ord[DetectionEngine::RAW_SNIFF_CAP];
    return (int)buildOrder(eng, ord) > visible;
}

void uiRawSniffScrollbarDrag(TFT_eSPI& t, int y, int screenW, int screenH,
                             const DetectionEngine& eng) {
    (void)t;
    const int top = listTopY(), bottom = rowsBottomY(screenW, screenH);
    const int bodyH = bottom - top;
    if (bodyH <= 0) return;
    const int visible = bodyH / rowHeight();
    uint8_t ord[DetectionEngine::RAW_SNIFF_CAP];
    const int count = buildOrder(eng, ord);
    if (count <= visible) return;
    int most = count - visible + 2;
    if (most < 0) most = 0;
    int fy = y - top;
    if (fy < 0) fy = 0;
    if (fy > bodyH) fy = bodyH;
    g_scroll = (int)((long)most * fy / bodyH);
}

void uiRawSniffTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, bool filterOpen) {
    const int w = t.width(), h = t.height();
    Theme::Palette saved = Theme::dimPaletteForOverlay(179);
    const int bodyBottom = Theme::computeButtonBar(w, h).y - 4;
    if (!Theme::stillBackdrop(t)) switch (Settings::background()) {
        case Settings::Background::STARFIELD: Theme::drawStarfield(t, now, 0, bodyBottom); break;
        case Settings::Background::TOASTERS:   Theme::drawFlyingToasters(t, now, 0, bodyBottom); break;
        case Settings::Background::AQUARIUM:   Theme::drawAquarium(t, now, 0, bodyBottom); break;
        case Settings::Background::TERMINAL:   Theme::drawTerminalLog(t, now, 0, bodyBottom); break;
        case Settings::Background::FIREFLIES:  Theme::drawFireflies(t, now, 0, bodyBottom); break;
        case Settings::Background::FIRE:       Theme::drawFire(t, now, 0, bodyBottom); break;
        case Settings::Background::SNOWFALL:   Theme::drawSnowfall(t, now, 0, bodyBottom); break;
        case Settings::Background::SPECTRUM:   Theme::drawGibson(t, now, 0, bodyBottom, eng); break;
        case Settings::Background::SYNTHWAVE:  Theme::drawSynthwave(t, now, 0, bodyBottom); break;
        case Settings::Background::ALLEY:     Theme::drawAlley(t, now, 0, bodyBottom); break;
        case Settings::Background::BLACK:      t.fillRect(0, 0, w, bodyBottom, Theme::BG); break;
        default:                               Theme::drawDigitalRain(t, now, 0, bodyBottom, true); break;
    }
    Theme::restorePalette(saved);
    t.fillRect(0, 0, w, bodyBottom, Theme::BG);   // dark Wireshark-like pane

    if (s_detail) drawDetail(t, w, h);
    else          drawList(t, now, eng, w, h);
    drawBottomBar(t, w, h);
    if (filterOpen) drawFilterPanel(t, w, h);
}

RawSniffTap uiRawSniffTap(TFT_eSPI& t, const DetectionEngine& eng,
                          int x, int y, int screenW, int screenH) {
    int bx, by, bw, bh, cx, cy, cw, ch;
    bottomRects(screenW, screenH, bx, by, bw, bh, cx, cy, cw, ch);
    if (x >= bx && x <= bx + bw && y >= by && y <= by + bh) return RawSniffTap::BACK;
    if (x >= cx && x <= cx + cw && y >= cy && y <= cy + ch) return RawSniffTap::CLEAR;

    if (s_detail) return RawSniffTap::NONE;

    // Sort / filter strip under the title bar.
    if (y >= TITLE_BOTTOM && y < TITLE_BOTTOM + stripH() && x >= 32) {
        return x >= screenW / 2 ? RawSniffTap::FILTER : RawSniffTap::SORT;
    }

    // Scrollbar lane: not a row tap (main drags it).
    if (x >= screenW - 16) return RawSniffTap::NONE;
    const int listTop = listTopY();
    const int rowsBottom = rowsBottomY(screenW, screenH);
    if (y < listTop || y >= rowsBottom) return RawSniffTap::NONE;
    const int rowH = rowHeight();
    const int row = g_scroll + (y - listTop) / rowH;
    uint8_t ord[DetectionEngine::RAW_SNIFF_CAP];
    const uint8_t count = buildOrder(eng, ord);
    if (row < 0 || row >= (int)count) return RawSniffTap::NONE;
    const uint8_t idx = ord[row];
    const DetectionEngine::RawSniffPacket* p = eng.rawSniffPacket(idx);
    if (!p) return RawSniffTap::NONE;
    s_sel = *p;
    s_selNo = eng.rawSniffTotal() - (uint32_t)idx;
    s_detail = true;
    g_hexScroll = 0;
    (void)t;
    return RawSniffTap::NONE;
}
