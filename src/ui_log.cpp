// SquachWatch-CYD — log screen implementation
#include "ui_log.h"
#include "ui_scroll.h"
#include "clock.h"
#include "theme.h"
#include "privacy.h"
#include "settings.h"
#include "blackbox.h"
#include "detection.h"
#include "log_index.h"
#include "regulars.h"
#include "ignore_list.h"
#include "devmeta.h"
#include <Arduino.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static int g_scroll = 0;

// ---- LOG filters -----------------------------------------------------------
// One active filter at a time: a preset (all/BLE/WiFi/watched/hunted/ignored)
// or one detection type. The panel is drawn over the list by uiLogTick().
enum class LogFilterKind : uint8_t { ALL, BLE, WIFI, WATCHED, HUNTED, IGNORED, NAMED, TYPE };
static LogFilterKind s_filterKind = LogFilterKind::ALL;
static DetectionType s_filterType = DetectionType::UNKNOWN;
static int g_fscroll = 0;
static const int LOG_FILTER_N = 7 + (int)CATALOGUE_N;

static bool filterActive() { return s_filterKind != LogFilterKind::ALL; }

static bool filterMatches(const uint8_t* mac, uint8_t type, uint8_t channel,
                          const DetectionEngine& eng) {
    switch (s_filterKind) {
        case LogFilterKind::BLE:     return channel == 0;
        case LogFilterKind::WIFI:    return channel > 0;
        case LogFilterKind::WATCHED: return eng.isWatched(mac, channel == 0);
        case LogFilterKind::HUNTED:  return eng.isHunted(mac, channel == 0);
        case LogFilterKind::IGNORED: return IgnoreList::contains(mac);
        case LogFilterKind::NAMED:   return DeviceMeta::nicknameFor(mac) != nullptr || DeviceMeta::isFavorite(mac);
        case LogFilterKind::TYPE:    return type == (uint8_t)s_filterType;
        default:                     return true;
    }
}

static void filterOptionLabel(int i, char* out, size_t n) {
    switch (i) {
        case 0: snprintf(out, n, "ALL"); return;
        case 1: snprintf(out, n, "BLE ONLY"); return;
        case 2: snprintf(out, n, "WIFI ONLY"); return;
        case 3: snprintf(out, n, "WATCHED"); return;
        case 4: snprintf(out, n, "HUNTED"); return;
        case 5: snprintf(out, n, "IGNORED"); return;
        case 6: snprintf(out, n, "NAMED / STARRED"); return;
        default:
            snprintf(out, n, "TYPE: %s", detectionTypeName(catalogueAt((uint8_t)(i - 7))));
            return;
    }
}

static int filterActiveOption() {
    switch (s_filterKind) {
        case LogFilterKind::BLE:     return 1;
        case LogFilterKind::WIFI:    return 2;
        case LogFilterKind::WATCHED: return 3;
        case LogFilterKind::HUNTED:  return 4;
        case LogFilterKind::IGNORED: return 5;
        case LogFilterKind::NAMED:   return 6;
        case LogFilterKind::TYPE: {
            const uint8_t ci = catalogueIndex(s_filterType);
            return ci < CATALOGUE_N ? 7 + (int)ci : -1;
        }
        default: return 0;
    }
}

void uiLogFilterName(char* out, size_t outLen) {
    if (!out || !outLen) return;
    switch (s_filterKind) {
        case LogFilterKind::BLE:     snprintf(out, outLen, "BLE"); return;
        case LogFilterKind::WIFI:    snprintf(out, outLen, "WIFI"); return;
        case LogFilterKind::WATCHED: snprintf(out, outLen, "WATCHED"); return;
        case LogFilterKind::HUNTED:  snprintf(out, outLen, "HUNTED"); return;
        case LogFilterKind::IGNORED: snprintf(out, outLen, "IGNORED"); return;
        case LogFilterKind::NAMED:   snprintf(out, outLen, "NAMED"); return;
        case LogFilterKind::TYPE:    snprintf(out, outLen, "%s", detectionTypeName(s_filterType)); return;
        default:                     snprintf(out, outLen, "ALL"); return;
    }
}

// Kept-row map for the flash half when a filter is active (raw kept-row index).
static uint16_t* s_fmap    = nullptr;
static uint16_t  s_fmapN   = 0;
static uint16_t  s_fmapCap = 0;
static bool      s_fmapOk  = false;
static uint16_t  s_fmapKept = 0;
static uint16_t  s_fmapIdx  = 0;
static uint8_t   s_fmapKind = 0xFF;
static uint8_t   s_fmapType = 0xFF;

static void freeFilterMap() {
    free(s_fmap);
    s_fmap = nullptr;
    s_fmapN = s_fmapCap = 0;
    s_fmapOk = false;
}

static bool pushFilterMap(uint16_t v) {
    if (s_fmapN == s_fmapCap) {
        const uint16_t c = s_fmapCap ? (uint16_t)(s_fmapCap * 2) : 64;
        uint16_t* grown = (uint16_t*)realloc(s_fmap, (size_t)c * sizeof(uint16_t));
        if (!grown) return false;
        s_fmap = grown;
        s_fmapCap = c;
    }
    s_fmap[s_fmapN++] = v;
    return true;
}

// ---- where a row comes from ---------------------------------------------

// ---- where a row comes from ---------------------------------------------
// The first rows are the engine's ring in RAM -- what the board can see, or
// saw a moment ago. Past those, the list carries straight on into the black
// box's sightings in flash, which is the history the ring used to hold
// before it was cut from two hundred rows to sixty-four.
//
// Flash is read a page at a time and held until the page changes, because
// the list is redrawn every frame and a read per row per frame would put the
// cache off for both cores twenty times a second. PAGE is a screenful of
// rows plus room to scroll before it has to read again.
static const uint8_t PAGE = 12;
static BlackBox::DetRecord s_page[PAGE];
static uint16_t s_pageFrom = 0;
static uint8_t  s_pageGot  = 0;
static bool     s_pageOk   = false;

static void invalidatePage() { s_pageOk = false; }

// ---- one row per device -----------------------------------------------------
// The flash keeps a record every time a device is first seen or comes back,
// today's included, so the same device used to appear as its live row AND a
// grey KEPT copy, and once more per visit on other days. LogIndex keeps the
// newest of each (MAC + type) that the ring does not already show; see
// log_index.h. Rebuilt when the LOG opens and when the ring changes -- a
// device from yesterday seen again today moves to the live rows, and its grey
// copy has to go -- but at most once a second, since a rebuild reads the
// whole flash history and a busy room adds rows several times a second.
// Three seconds, not one: each rebuild is a run of allocations up to 16 KB
// with the radios running, and a grey copy lingering two more seconds costs
// nothing. The index is let go when the LOG closes (uiLogLeave).
static bool     s_indexWanted = true;
static uint8_t  s_sigCount    = 0xFF;
static uint32_t s_sigNewest   = 0;
static uint16_t s_sigKept     = 0;
static uint32_t s_indexAt     = 0;
static const Detection* uiLogFlashRow(uint16_t want);
static void ensureFilterMap(const DetectionEngine& eng);

static void ensureIndex(const DetectionEngine& eng) {
    const uint8_t n = eng.logCount() > 64 ? 64 : eng.logCount();
    const Detection* newest = n ? eng.logAt(0) : nullptr;
    const uint32_t newestKey = newest ? LogIndex::key(newest->mac, (uint8_t)newest->type) : 0;
    const uint16_t kept = BlackBox::detectionsKept();
    const bool cleared = kept < s_sigKept;   // a CLR: positions mean nothing now
    const bool changed = n != s_sigCount || newestKey != s_sigNewest;
    if (!s_indexWanted && !cleared && !changed) return;
    if (!s_indexWanted && !cleared && millis() - s_indexAt < 3000) return;

    uint32_t keys[64];   // the ring's LOG_CAP; logCount() never exceeds it
    for (uint8_t i = 0; i < n; i++) {
        const Detection* d = eng.logAt(i);
        keys[i] = d ? LogIndex::key(d->mac, (uint8_t)d->type) : 0;
    }
    LogIndex::rebuild(keys, n);
    s_indexWanted = false;
    s_sigCount = n;
    s_sigNewest = newestKey;
    s_sigKept = kept;
    s_indexAt = millis();
    invalidatePage();
}

static uint16_t uiLogBaseCount(const DetectionEngine& eng) {
    ensureIndex(eng);
    if (!filterActive()) return (uint16_t)(eng.logCount() + LogIndex::count());
    ensureFilterMap(eng);
    uint16_t n = 0;
    for (uint8_t i = 0; i < eng.logCount(); i++) {
        const Detection* d = eng.logAt(i);
        if (d && filterMatches(d->mac, (uint8_t)d->type, d->channel, eng)) n++;
    }
    return (uint16_t)(n + s_fmapN);
}

static const Detection* uiLogBaseRow(const DetectionEngine& eng, int idx) {
    if (idx < 0) return nullptr;
    if (!filterActive()) {
        if (idx < (int)eng.logCount()) return eng.logAt((uint8_t)idx);
        return uiLogFlashRow((uint16_t)(idx - eng.logCount()));
    }
    ensureFilterMap(eng);
    for (uint8_t i = 0; i < eng.logCount(); i++) {
        const Detection* d = eng.logAt(i);
        if (!d || !filterMatches(d->mac, (uint8_t)d->type, d->channel, eng)) continue;
        if (idx == 0) return d;
        idx--;
    }
    if (idx >= (int)s_fmapN) return nullptr;
    return uiLogFlashRow(s_fmap[idx]);
}

// ---- DEVICE LIBRARY tab -----------------------------------------------------
// A compact copy of the newest unique devices, so a tab can sort them without
// walking flash on every frame. The full row behind each entry is fetched by
// uiLogRowDetail() when one is opened.
enum class LogTab : uint8_t { LOG, LIBRARY };
static LogTab  s_tab = LogTab::LOG;
static uint8_t s_libSort = 0;   // 0 RECENT, 1 NAME, 2 TYPE, 3 SIGNAL, 4 HITS

struct LibEnt {
    uint16_t row;
    uint8_t  mac[6];
    uint8_t  type;
    uint8_t  channel;
    uint8_t  restored;
    int8_t   rssi;
    uint16_t hits;
    uint32_t firstSeen;
    char     name[20];
};
static const uint16_t LIB_CAP = 128;
static LibEnt   s_lib[LIB_CAP];
static uint16_t s_libN = 0;
static bool     s_libOk = false;
static uint16_t s_libBaseCount = 0xFFFF;

static bool libTab() { return s_tab == LogTab::LIBRARY; }

static const char* libName(const LibEnt& e) {
    const char* n = DeviceMeta::nicknameFor(e.mac);
    if (n && n[0]) return n;
    return e.name;
}

static int libNameCmp(const LibEnt& a, const LibEnt& b) {
    const char* x = libName(a);
    const char* y = libName(b);
    for (; *x && *y; x++, y++) {
        const int cx = toupper((unsigned char)*x), cy = toupper((unsigned char)*y);
        if (cx != cy) return cx - cy;
    }
    return toupper((unsigned char)*x) - toupper((unsigned char)*y);
}

static bool libBefore(const LibEnt& a, const LibEnt& b) {
    switch (s_libSort) {
        case 1: {
            const int c = libNameCmp(a, b);
            if (c) return c < 0;
            return memcmp(a.mac, b.mac, 6) < 0;
        }
        case 2:
            if (a.type != b.type) return a.type < b.type;
            return libNameCmp(a, b) < 0;
        case 3:
            if (a.rssi != b.rssi) return a.rssi > b.rssi;
            return a.row < b.row;
        case 4:
            if (a.hits != b.hits) return a.hits > b.hits;
            return a.row < b.row;
        default:
            return a.row < b.row;
    }
}

static void rebuildLib(const DetectionEngine& eng) {
    ensureIndex(eng);
    const uint16_t baseN = uiLogBaseCount(eng);
    s_libN = 0;
    const uint16_t lim = baseN < LIB_CAP ? baseN : LIB_CAP;
    for (uint16_t i = 0; i < lim; i++) {
        const Detection* d = uiLogBaseRow(eng, i);
        if (!d) break;
        LibEnt& e = s_lib[s_libN];
        e.row = i;
        memcpy(e.mac, d->mac, 6);
        e.type = (uint8_t)d->type;
        e.channel = d->channel;
        e.restored = d->restored;
        e.rssi = d->rssi;
        e.hits = d->hits ? d->hits : 1;
        e.firstSeen = d->firstSeen;
        memcpy(e.name, d->name, sizeof e.name);
        e.name[sizeof e.name - 1] = '\0';
        s_libN++;
    }
    // Insertion sort: at most 128 entries, and the list is already nearly
    // ordered for RECENT.
    for (uint16_t i = 1; i < s_libN; i++) {
        const LibEnt key = s_lib[i];
        int j = (int)i - 1;
        while (j >= 0 && libBefore(key, s_lib[j])) { s_lib[j + 1] = s_lib[j]; j--; }
        s_lib[j + 1] = key;
    }
    s_libOk = true;
    s_libBaseCount = baseN;
}

static void ensureLib(const DetectionEngine& eng) {
    ensureIndex(eng);
    const uint16_t baseN = uiLogBaseCount(eng);
    if (!s_libOk || baseN != s_libBaseCount) rebuildLib(eng);
}

static uint16_t libCount(const DetectionEngine& eng) {
    ensureLib(eng);
    uint16_t n = 0;
    for (uint16_t i = 0; i < s_libN; i++) {
        const LibEnt& e = s_lib[i];
        if (!filterActive() || filterMatches(e.mac, e.type, e.channel, eng)) n++;
    }
    return n;
}

static const LibEnt* libAt(const DetectionEngine& eng, int idx) {
    if (idx < 0) return nullptr;
    ensureLib(eng);
    for (uint16_t i = 0; i < s_libN; i++) {
        const LibEnt& e = s_lib[i];
        if (filterActive() && !filterMatches(e.mac, e.type, e.channel, eng)) continue;
        if (idx == 0) return &e;
        idx--;
    }
    return nullptr;
}

uint16_t uiLogRowCount(const DetectionEngine& eng) {
    if (libTab()) return libCount(eng);
    return uiLogBaseCount(eng);
}

const Detection* uiLogRow(const DetectionEngine& eng, int idx) {
    if (libTab()) {
        const LibEnt* e = libAt(eng, idx);
        if (!e) return nullptr;
        static Detection row;
        memset(&row, 0, sizeof row);
        memcpy(row.mac, e->mac, 6);
        row.rssi      = e->rssi;
        row.channel   = e->channel;
        row.type      = e->type < (uint8_t)DetectionType::COUNT ? (DetectionType)e->type : DetectionType::UNKNOWN;
        row.restored  = e->restored;
        row.conf      = Confidence::MED_CONF;
        row.firstSeen = e->firstSeen;
        row.lastSeen  = 0;
        row.hits      = e->hits;
        row.prevRssi  = e->rssi;
        memcpy(row.name, e->name, sizeof row.name);
        row.name[sizeof row.name - 1] = '\0';
        return &row;
    }
    return uiLogBaseRow(eng, idx);
}

const Detection* uiLogRowDetail(const DetectionEngine& eng, int idx) {
    if (libTab()) {
        const LibEnt* e = libAt(eng, idx);
        if (!e) return nullptr;
        return uiLogBaseRow(eng, e->row);
    }
    return uiLogBaseRow(eng, idx);
}

bool uiLogIsLibrary() { return libTab(); }

void uiLogSetTab(int tab) {
    const LogTab t = tab == 1 ? LogTab::LIBRARY : LogTab::LOG;
    if (t == s_tab) return;
    s_tab = t;
    g_scroll = 0;
    invalidatePage();
    s_libOk = false;
}

void uiLogSortCycle() {
    s_libSort = (uint8_t)((s_libSort + 1) % 5);
    g_scroll = 0;
    s_libOk = false;
}

static const char* sortLabel() {
    switch (s_libSort) {
        case 1: return "NAME";
        case 2: return "TYPE";
        case 3: return "SIGNAL";
        case 4: return "HITS";
        default: return "RECENT";
    }
}

static const Detection* uiLogFlashRow(uint16_t want) {
    if (want >= LogIndex::count()) return nullptr;
    if (!s_pageOk || want < s_pageFrom || want >= (uint16_t)(s_pageFrom + s_pageGot)) {
        uint16_t at[PAGE];
        uint8_t n = 0;
        for (uint16_t r = want; r < LogIndex::count() && n < PAGE; r++) {
            uint16_t p;
            if (!LogIndex::position(r, p)) break;
            at[n++] = p;
        }
        s_pageFrom = want;
        s_pageGot  = (uint8_t)BlackBox::readDetectionsAt(at, n, s_page);
        // Short only if records were worn away mid-list; anything past
        // them would land on the wrong row, so the page ends there.
        s_pageOk   = s_pageGot > 0;
        if (!s_pageOk) return nullptr;
    }
    if (want >= (uint16_t)(s_pageFrom + s_pageGot)) return nullptr;
    const BlackBox::DetRecord& r = s_page[want - s_pageFrom];

    // Built into one row of its own, because everything downstream -- the
    // drawing, the long press, the confirm panel -- speaks Detection.
    static Detection row;
    memset(&row, 0, sizeof row);
    memcpy(row.mac, r.mac, 6);
    row.rssi      = r.rssi;
    row.channel   = r.channel;
    row.type      = r.type < (uint8_t)DetectionType::COUNT ? (DetectionType)r.type
                                                           : DetectionType::UNKNOWN;
    row.conf      = r.conf <= (uint8_t)Confidence::HIGH_CONF ? (Confidence)r.conf
                                                             : Confidence::LOW_CONF;
    row.restored  = 1;
    row.firstSeen = r.epoch;        // a wall-clock second, not a millis() stamp
    row.hits      = r.hits ? r.hits : 1;
    row.prevRssi  = r.rssi;
    memcpy(row.name, r.name, sizeof row.name);
    row.name[sizeof row.name - 1] = '\0';
    // The vendor is a pointer into the signature tables everywhere else, and
    // the text read back from flash has nowhere to live -- so the row keeps
    // the name it was given and leaves the vendor empty, which vendorText()
    // already handles.
    return &row;
}

// Walk the flash half once when a filter is on, keeping the kept-row
// positions that match. Signature-checked: rebuilds when the filter, the
// deduplicated index or the black box's count changes.
static void ensureFilterMap(const DetectionEngine& eng) {
    if (!filterActive()) return;
    const uint16_t kept = BlackBox::detectionsKept();
    const uint16_t idxN = LogIndex::count();
    if (s_fmapOk && s_fmapKept == kept && s_fmapIdx == idxN &&
        s_fmapKind == (uint8_t)s_filterKind && s_fmapType == (uint8_t)s_filterType) return;
    s_fmapN = 0;
    uint16_t r = 0;
    while (r < idxN) {
        uint16_t at[PAGE];
        uint8_t n = 0;
        const uint16_t base = r;
        while (r < idxN && n < PAGE) {
            uint16_t p;
            if (!LogIndex::position(r, p)) { r = idxN; break; }
            at[n++] = p;
            r++;
        }
        if (!n) break;
        BlackBox::DetRecord recs[PAGE];
        const uint8_t got = (uint8_t)BlackBox::readDetectionsAt(at, n, recs);
        for (uint8_t k = 0; k < got; k++) {
            if (filterMatches(recs[k].mac, recs[k].type, recs[k].channel, eng)) {
                if (!pushFilterMap((uint16_t)(base + k))) break;
            }
        }
        if (got < n) break;
    }
    s_fmapOk = true;
    s_fmapKept = kept;
    s_fmapIdx = idxN;
    s_fmapKind = (uint8_t)s_filterKind;
    s_fmapType = (uint8_t)s_filterType;
}

void uiLogFilterSelectIndex(int option) {
    if (option < 0 || option >= LOG_FILTER_N) return;
    switch (option) {
        case 0: s_filterKind = LogFilterKind::ALL; break;
        case 1: s_filterKind = LogFilterKind::BLE; break;
        case 2: s_filterKind = LogFilterKind::WIFI; break;
        case 3: s_filterKind = LogFilterKind::WATCHED; break;
        case 4: s_filterKind = LogFilterKind::HUNTED; break;
        case 5: s_filterKind = LogFilterKind::IGNORED; break;
        case 6: s_filterKind = LogFilterKind::NAMED; break;
        default:
            s_filterKind = LogFilterKind::TYPE;
            s_filterType = catalogueAt((uint8_t)(option - 7));
            break;
    }
    g_scroll = 0;
    g_fscroll = 0;
    invalidatePage();
    s_fmapOk = false;
    s_indexWanted = true;
}

void uiLogLeave() {
    // The index's position list (up to 4 KB) is only for this screen; it
    // used to stay allocated from the first LOG visit until a restart.
    if (LogIndex::filtering()) LogIndex::release();
    freeFilterMap();
    s_indexWanted = true;
}

void uiLogInit(TFT_eSPI& t) {
    g_scroll = 0;
    g_fscroll = 0;
    invalidatePage();
    freeFilterMap();
    s_indexWanted = true;
    // fillScreen() relies on TFT_eSPI's base-class width/height, which
    // TFT_eSprite::createSprite() never updates — it leaves stale
    // remnants of whatever screen was drawn before when t is a sprite.
    t.fillRect(0, 0, t.width(), t.height(), Theme::BG);
}

void uiLogScroll(int delta) {
    invalidatePage();
    g_scroll += delta;
    if (g_scroll < 0) g_scroll = 0;
}

// RING (tag_ring.h): on a tracker's panel, on the boards built with it, a
// full-width row of its own between IGNORE/MORE INFO and CANCEL. The panel
// grows by that row; nothing else moves.
static bool s_ringRow = false;
static bool s_ringing = false;
static int  s_rgX, s_rgY, s_rgW, s_rgH;
void uiLogSetConfirmRing(bool show) { s_ringRow = show; }
void uiLogSetRinging(bool on)       { s_ringing = on; }

// Confirm panel geometry/drawing/hit-test. A 2x2 grid (WATCH/HUNT on
// top, INFO/CANCEL below) rather than the single row of three
// ui_rawscan.cpp's identical-minus-INFO panel uses (see that module's
// own comment for why it doesn't get a fourth button) -- a single row
// of four got too cramped on the narrowest 240px rotation once CANCEL
// had to share the row with three other labels.
static void confirmRects(int screenW, int screenH,
                          int& px, int& py, int& pw, int& ph,
                          int& wX, int& wY, int& wW, int& wH,
                          int& huX, int& huY, int& huW, int& huH,
                          int& infX, int& infY, int& infW, int& infH,
                          int& igX, int& igY, int& igW, int& igH,
                          int& cnX, int& cnY, int& cnW, int& cnH) {
    pw = screenW - 40;
    if (pw > 240) pw = 240;
    if (Theme::compact()) {
        // 135 rows: no question line, the name in the built-in face, and
        // shorter buttons closer together. Same five, same places.
        pw = screenW - 16;
        const int margin = 6, gap = 4, btnH = 20;
        ph = 104 + (s_ringRow ? btnH + gap : 0);
        px = (screenW - pw) / 2;
        py = (screenH - ph) / 2;
        const int btnW = (pw - 2 * margin - gap) / 2;
        cnY = py + ph - btnH - margin; cnH = btnH; cnX = px + margin; cnW = pw - 2 * margin;
        s_rgX = cnX; s_rgW = cnW; s_rgH = btnH; s_rgY = cnY - gap - btnH;
        igY = infY = (s_ringRow ? s_rgY : cnY) - gap - btnH; igH = infH = btnH;
        igX = px + margin; igW = btnW; infX = igX + btnW + gap; infW = btnW;
        wY = huY = igY - gap - btnH; wH = huH = btnH;
        wX = px + margin; wW = btnW; huX = wX + btnW + gap; huW = btnW;
        return;
    }
    // Was 132 for a 2x2 grid. IGNORE makes it three rows: WATCH/HUNT,
    // IGNORE/MORE INFO, then CANCEL alone across the bottom. CANCEL gets
    // the full width because it is the one button you hit by reflex and
    // the one that must never be mistaken for its neighbour.
    const int margin = 10, gap = 8, btnH = 24;
    ph = 164 + (s_ringRow ? btnH + gap : 0);
    px = (screenW - pw) / 2;
    py = (screenH - ph) / 2;
    int btnW = (pw - 2 * margin - gap) / 2;

    cnY = py + ph - btnH - margin;
    cnH = btnH;
    cnX = px + margin;
    cnW = pw - 2 * margin;
    s_rgX = cnX; s_rgW = cnW; s_rgH = btnH; s_rgY = cnY - gap - btnH;

    igY = infY = (s_ringRow ? s_rgY : cnY) - gap - btnH;
    igH = infH = btnH;
    igX  = px + margin;       igW  = btnW;
    infX = igX + btnW + gap;  infW = btnW;

    wY = huY = igY - gap - btnH;
    wH = huH = btnH;
    wX  = px + margin;      wW  = btnW;
    huX = wX + btnW + gap;  huW = btnW;
}

LogConfirmTap uiLogHitConfirm(int x, int y, int screenW, int screenH) {
    int px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH, infX, infY, infW, infH,
        igX, igY, igW, igH, cnX, cnY, cnW, cnH;
    confirmRects(screenW, screenH, px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH,
                 infX, infY, infW, infH, igX, igY, igW, igH, cnX, cnY, cnW, cnH);
    if (x >= wX && x <= wX + wW && y >= wY && y <= wY + wH) return LogConfirmTap::WATCH;
    if (x >= huX && x <= huX + huW && y >= huY && y <= huY + huH) return LogConfirmTap::HUNT;
    if (x >= igX && x <= igX + igW && y >= igY && y <= igY + igH) return LogConfirmTap::IGNORE;
    if (x >= infX && x <= infX + infW && y >= infY && y <= infY + infH) return LogConfirmTap::INFO;
    if (x >= cnX && x <= cnX + cnW && y >= cnY && y <= cnY + cnH) return LogConfirmTap::CANCEL;
    if (s_ringRow && x >= s_rgX && x <= s_rgX + s_rgW && y >= s_rgY && y <= s_rgY + s_rgH) return LogConfirmTap::RING;
    return LogConfirmTap::NONE;
}

static bool    s_whereHas = false;
static int32_t s_whereLat = 0, s_whereLon = 0;
void uiLogSetConfirmWhere(bool has, int32_t lat7, int32_t lon7) {
    s_whereHas = has; s_whereLat = lat7; s_whereLon = lon7;
}

// "SEEN AT 41.43910,-123.69580" (Bluff Creek, where the 1967 film was shot):
// five decimals is about a metre, more than any fix this board is given can
// claim.
static void whereText(char* out, size_t n) {
    const long la = (long)s_whereLat, lo = (long)s_whereLon;
    snprintf(out, n, "SEEN AT %s%ld.%05ld,%s%ld.%05ld",
             la < 0 ? "-" : "", labs(la) / 10000000L, (labs(la) % 10000000L) / 100L,
             lo < 0 ? "-" : "", labs(lo) / 10000000L, (labs(lo) % 10000000L) / 100L);
}

static void drawConfirmPanel(TFT_eSPI& t, int w, int h, const char* label, bool watched, bool hunted, bool ignored) {
    int px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH, infX, infY, infW, infH,
        igX, igY, igW, igH, cnX, cnY, cnW, cnH;
    confirmRects(w, h, px, py, pw, ph, wX, wY, wW, wH, huX, huY, huW, huH,
                 infX, infY, infW, infH, igX, igY, igW, igH, cnX, cnY, cnW, cnH);
    t.fillRoundRect(px, py, pw, ph, 6, Theme::BG);
    t.drawRoundRect(px, py, pw, ph, 6, Theme::PURPLE);

    if (Theme::compact()) {
        t.setTextWrap(false);
        t.setTextSize(2);
        char nm[24];
        snprintf(nm, sizeof nm, "%s", label);
        while (nm[0] && t.textWidth(nm) > pw - 12) nm[strlen(nm) - 1] = '\0';
        t.setTextColor(Theme::RED, Theme::BG);
        t.setCursor(px + (pw - t.textWidth(nm)) / 2, py + 6);
        t.print(nm);
        Theme::drawButton(t, wX, wY, wW, wH, watched ? "UNWATCH" : "WATCH", watched, 1);
        Theme::drawButton(t, huX, huY, huW, huH, hunted ? "STOP HUNT" : "HUNT", hunted, 1);
        Theme::drawButton(t, igX, igY, igW, igH, ignored ? "UN-IGNORE" : "IGNORE", ignored, 1);
        Theme::drawButton(t, infX, infY, infW, infH, "MORE INFO", false, 1);
        if (s_ringRow) Theme::drawButton(t, s_rgX, s_rgY, s_rgW, s_rgH, s_ringing ? "RINGING..." : "RING IT", s_ringing, 1);
        Theme::drawButton(t, cnX, cnY, cnW, cnH, "CANCEL", false, 1);
        return;
    }

    t.setTextWrap(false);
    t.setTextSize(1);
    t.setTextColor(Theme::CYAN, Theme::BG);
    char where[40];
    if (s_whereHas) whereText(where, sizeof where);
    const char* q = s_whereHas ? where : "TRACK THIS TARGET?";
    int qw = t.textWidth(q);
    t.setCursor(px + (pw - qw) / 2, py + 8);
    t.print(q);

    // The Bangers glyph table is uppercase-only (it was built for
    // hardcoded shout-caps strings like "RING"/"FLOCK") -- lowercase
    // letters have no glyph and silently vanish (bangersFind() returns
    // null, drawBangersPass() skips it), which is why a real device
    // label like "Apple" rendered as just "A". Upper-case a local copy
    // before measuring/drawing rather than touching the caller's label.
    char upperLabel[32];
    uint8_t li = 0;
    for (; label[li] && li < sizeof(upperLabel) - 1; li++) upperLabel[li] = toupper((unsigned char)label[li]);
    upperLabel[li] = 0;

    int lw = Theme::bangersTextWidth(upperLabel, Theme::BangersSize::MD);
    int maxLw = pw - 16;
    if (lw > maxLw) lw = maxLw; // clipped, not shrunk -- real labels fit comfortably as-is
    Theme::drawBangersText(t, px + (pw - lw) / 2, py + 26, upperLabel, Theme::RED, Theme::BangersSize::MD);

    // See ui_rawscan.cpp's copy of this panel: toggling, so the label names
    // the next tap rather than the thing already done.
    Theme::drawButton(t, wX, wY, wW, wH, watched ? "UNWATCH" : "WATCH", watched);
    // Toggles like WATCH beside it -- see that button's comment.
    Theme::drawButton(t, huX, huY, huW, huH, hunted ? "STOP HUNT" : "HUNT", hunted);
    // Toggles too (issue #18): the only way to tell a device was ignored used
    // to be tapping IGNORE again and reading which toast came back.
    Theme::drawButton(t, igX, igY, igW, igH, ignored ? "UN-IGNORE" : "IGNORE", ignored);
    Theme::drawButton(t, infX, infY, infW, infH, "MORE INFO", false);
    // RING: asks the tracker to beep (tag_ring.h). Held down while it does.
    if (s_ringRow) Theme::drawButton(t, s_rgX, s_rgY, s_rgW, s_rgH, s_ringing ? "RINGING..." : "RING IT", s_ringing);
    Theme::drawButton(t, cnX, cnY, cnW, cnH, "CANCEL", false);
}

// Row geometry, shared by uiLogTick() (drawing) and uiLogRowAt() (hit
// testing) so the two can never drift apart -- same reasoning as
// ui_rawscan.cpp's rowLayout(): rowH depends on live font metrics, not
// a compile-time constant.
static void rowLayout(TFT_eSPI& t, int bodyTop, int& detailY, int& rowH) {
    if (Theme::compact()) {
        // One line a row on a 135-row screen: type, name or address,
        // signal, time. The address and the count are a press away, on
        // MORE INFO.
        t.setTextSize(1);
        detailY = 3;
        rowH = t.fontHeight() + 7;
        (void)bodyTop;
        return;
    }
    t.setTextSize(2);
    int nameH = t.fontHeight();
    Theme::bodyFontOn(t);           // the detail line's face (16 rows on the large panels)
    int detailH = t.fontHeight();
    Theme::bodyFontOff(t);
    // Each row is a card now, the same panel Settings draws: two pixels of
    // air above the type label, three below the detail line, and the card's
    // own two-pixel gap under that.
    const int topPad = 3;
    detailY = topPad + nameH;
    rowH = topPad + nameH + detailH + 3 + 2;
    (void)bodyTop;
}

// Tab strip, filter strip (and sort strip in the library), then the list.
static int logStripH() { return Theme::compact() ? 13 : 19; }
static int logTabH()   { return Theme::compact() ? 15 : 18; }
static int logTabTop() { return 16; }
static int logFilterTop() { return 16 + logTabH(); }
static int logSortTop()   { return logFilterTop() + logStripH(); }
static int logListTop() {
    return 16 + logTabH() + logStripH() + (libTab() ? logStripH() : 0);
}

int uiLogTabHit(int x, int y, int screenW, int screenH) {
    (void)screenH;
    const int top = logTabTop(), h = logTabH();
    if (y < top || y >= top + h) return -1;
    if (x < 32 || x >= screenW) return -1;
    const int mid = 32 + (screenW - 32) / 2;
    return x < mid ? 0 : 1;
}

bool uiLogSortBarHit(int x, int y, int screenW, int screenH) {
    (void)screenH;
    if (!libTab()) return false;
    const int top = logSortTop(), h = logStripH();
    return x >= 32 && x < screenW - 2 && y >= top && y < top + h;
}

int uiLogRowAt(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    Theme::ButtonBarGeom bar = Theme::computeButtonBar(screenW, screenH);
    const int bodyTop = logListTop(), bodyBottom = bar.y - 4;
    if (x >= screenW - 16) return -1;        // the scrollbar's touch lane
    if (y < bodyTop || y >= bodyBottom) return -1;
    int detailY, rowH;
    rowLayout(t, bodyTop, detailY, rowH);
    return g_scroll + (y - bodyTop) / rowH;
}

// ---- wide, draggable scrollbar --------------------------------------------
static void drawLogScrollbar(TFT_eSPI& t, int w, int top, int bodyH,
                             int count, int visible) {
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

bool uiLogScrollbarHit(TFT_eSPI& t, int x, int y, int screenW, int screenH,
                       const DetectionEngine& eng) {
    Theme::ButtonBarGeom bar = Theme::computeButtonBar(screenW, screenH);
    const int top = logListTop(), bottom = bar.y - 4;
    if (x < screenW - 16 || x >= screenW) return false;
    if (y < top || y >= bottom) return false;
    int detailY, rowH;
    rowLayout(t, top, detailY, rowH);
    if (rowH <= 0) return false;
    const int visible = (bottom - top) / rowH;
    return uiLogRowCount(eng) > (uint16_t)visible;
}

void uiLogScrollbarDrag(TFT_eSPI& t, int y, int screenW, int screenH,
                        const DetectionEngine& eng) {
    Theme::ButtonBarGeom bar = Theme::computeButtonBar(screenW, screenH);
    const int top = logListTop(), bottom = bar.y - 4;
    const int bodyH = bottom - top;
    if (bodyH <= 0) return;
    int detailY, rowH;
    rowLayout(t, top, detailY, rowH);
    if (rowH <= 0) return;
    const int visible = bodyH / rowH;
    const int count = uiLogRowCount(eng);
    if (count <= visible) return;
    int most = count - visible + 2;
    if (most < 0) most = 0;
    int fy = y - top;
    if (fy < 0) fy = 0;
    if (fy > bodyH) fy = bodyH;
    g_scroll = (int)((long)most * fy / bodyH);
    invalidatePage();
}

// ---- filter panel ---------------------------------------------------------
static void filterPanelRects(TFT_eSPI& t, int w, int h, int& px, int& py,
                             int& pw, int& ph, int& rowH) {
    (void)t;
    pw = w - 16;
    if (pw > 260) pw = 260;
    ph = h - 24;
    if (ph > 300) ph = 300;
    px = (w - pw) / 2;
    py = (h - ph) / 2;
    rowH = Theme::compact() ? 13 : 17;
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

bool uiLogFilterPanelHit(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, screenW, screenH, px, py, pw, ph, rowH);
    return x >= px && x <= px + pw && y >= py && y <= py + ph;
}

int uiLogFilterHit(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, screenW, screenH, px, py, pw, ph, rowH);
    int top, bottom;
    const int vis = filterVisibleRows(t, screenH, top, bottom);
    if (x < px || x > px + pw || y < top || y >= bottom) return -1;
    int most = LOG_FILTER_N - vis;
    if (most < 0) most = 0;
    if (g_fscroll > most) g_fscroll = most;
    if (g_fscroll < 0) g_fscroll = 0;
    const int row = g_fscroll + (y - top) / rowH;
    return row >= 0 && row < LOG_FILTER_N ? row : -1;
}

void uiLogFilterScroll(int delta) {
    g_fscroll += delta;
    if (g_fscroll < 0) g_fscroll = 0;
}

bool uiLogFilterBarHit(TFT_eSPI& t, int x, int y, int screenW, int screenH) {
    (void)t;
    (void)screenH;
    const int top = logFilterTop(), h = logStripH();
    return x >= 32 && x < screenW - 2 && y >= top && y < top + h;
}

static void drawTabStrip(TFT_eSPI& t, int w) {
    const int sy = logTabTop(), sh = logTabH();
    const int x0 = 32, x1 = w;
    const int mid = x0 + (x1 - x0) / 2;
    t.fillRect(x0, sy, x1 - x0, sh, Theme::BG);
    t.setTextWrap(false);
    t.setTextSize(1);
    const int ty = sy + (sh - t.fontHeight()) / 2;
    const bool lib = libTab();
    if (!lib) t.fillRect(x0, sy, mid - x0, sh - 1, Theme::PURPLE);
    else     t.fillRect(mid, sy, x1 - mid, sh - 1, Theme::PURPLE);
    t.setTextColor(lib ? Theme::CYAN : Theme::WHITE, lib ? Theme::BG : Theme::PURPLE);
    const char* l = "LOG";
    t.setCursor(x0 + (mid - x0 - t.textWidth(l)) / 2, ty);
    t.print(l);
    t.setTextColor(lib ? Theme::WHITE : Theme::CYAN, lib ? Theme::PURPLE : Theme::BG);
    const char* r = Theme::compact() ? "LIBRARY" : "DEVICE LIBRARY";
    t.setCursor(mid + (x1 - mid - t.textWidth(r)) / 2, ty);
    t.print(r);
    t.drawFastHLine(x0, sy + sh - 1, x1 - x0, Theme::PURPLE);
}

static void drawSortStrip(TFT_eSPI& t, int w) {
    const int sy = logSortTop(), sh = logStripH();
    t.fillRect(32, sy, w - 32, sh, Theme::BG);
    t.drawFastHLine(32, sy + sh - 1, w - 32, Theme::PURPLE);
    t.setTextWrap(false);
    t.setTextSize(1);
    const int ty = sy + (sh - t.fontHeight()) / 2;
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(34, ty);
    t.print("SORT:");
    t.setTextColor(Theme::AMBER, Theme::BG);
    t.print(sortLabel());
    const char* hint = "[ CHANGE ]";
    const int hx = w - t.textWidth(hint) - 4;
    if (hx > 34 + t.textWidth("SORT: SIGNAL") + 6) {
        t.setTextColor(Theme::VAPOR_PINK, Theme::BG);
        t.setCursor(hx, ty);
        t.print(hint);
    }
}

static void drawFilterStrip(TFT_eSPI& t, int w) {
    const int sy = logFilterTop(), sh = logStripH();
    // Leave the top-left corner icons (they reach to y=20) untouched.
    t.fillRect(32, sy, w - 32, sh, Theme::BG);
    t.drawFastHLine(32, sy + sh - 1, w - 32, Theme::PURPLE);
    t.setTextWrap(false);
    t.setTextSize(1);
    char fn[28];
    uiLogFilterName(fn, sizeof fn);
    char label[44];
    snprintf(label, sizeof label, "FILTER: %s", fn);
    const int ty = sy + (sh - t.fontHeight()) / 2;
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(34, ty);
    t.print("FILTER:");
    t.setTextColor(filterActive() ? Theme::AMBER : Theme::WHITE, Theme::BG);
    t.print(fn);
    const char* hint = "[ CHANGE ]";
    const int hx = w - t.textWidth(hint) - 4;
    if (hx > 34 + t.textWidth(label) + 4) {
        t.setTextColor(Theme::VAPOR_PINK, Theme::BG);
        t.setCursor(hx, ty);
        t.print(hint);
    }
}

static void drawFilterPanel(TFT_eSPI& t, int w, int h) {
    int px, py, pw, ph, rowH;
    filterPanelRects(t, w, h, px, py, pw, ph, rowH);
    int top, bottom;
    const int vis = filterVisibleRows(t, h, top, bottom);
    int most = LOG_FILTER_N - vis;
    if (most < 0) most = 0;
    if (g_fscroll > most) g_fscroll = most;
    if (g_fscroll < 0) g_fscroll = 0;

    t.fillRoundRect(px, py, pw, ph, 6, Theme::BG);
    t.drawRoundRect(px, py, pw, ph, 6, Theme::PURPLE);
    t.setTextWrap(false);
    t.setTextSize(1);
    t.setTextColor(Theme::CYAN, Theme::BG);
    t.setCursor(px + 8, py + 4);
    t.print("LOG FILTER");
    const char* hint = "TAP ONE";
    const int hx = px + pw - t.textWidth(hint) - 6;
    if (hx > px + 8 + t.textWidth("LOG FILTER") + 4) {
        t.setTextColor(Theme::W95_SHADOW, Theme::BG);
        t.setCursor(hx, py + 4);
        t.print(hint);
    }
    t.drawFastHLine(px + 4, py + 15, pw - 8, Theme::PURPLE);

    const int active = filterActiveOption();
    for (int i = 0; i < vis; i++) {
        const int opt = g_fscroll + i;
        if (opt >= LOG_FILTER_N) break;
        const int ry = top + i * rowH;
        char lbl[32];
        filterOptionLabel(opt, lbl, sizeof lbl);
        const bool on = opt == active;
        if (on) {
            t.fillRect(px + 4, ry, pw - 8 - 10, rowH - 1, Theme::PURPLE);
            t.setTextColor(Theme::WHITE, Theme::PURPLE);
        } else {
            t.setTextColor(opt < 6 ? Theme::AMBER : Theme::VAPOR_PINK, Theme::BG);
        }
        t.setCursor(px + 10, ry + (rowH - t.fontHeight()) / 2 + 1);
        t.print(lbl);
        if (on) {
            const char* sel = "* ";
            const int sx = px + 4 + 6;
            (void)sel; (void)sx;
        }
    }
    if (most > 0) {
        const int sx = px + pw - 9, bh = bottom - top;
        t.drawFastVLine(sx, top, bh, Theme::PURPLE);
        int th = bh * vis / LOG_FILTER_N;
        if (th < 10) th = 10;
        const int ty = top + (bh - th) * g_fscroll / most;
        t.fillRect(sx - 1, ty, 3, th, Theme::CYAN);
    }
}

static uint16_t deviceNameColor(const uint8_t* mac, uint16_t fallback) {
    switch (DeviceMeta::colorFor(mac)) {
        case 1: return Theme::CYAN;
        case 2: return Theme::GREEN;
        case 3: return Theme::AMBER;
        case 4: return Theme::VAPOR_PINK;
        case 5: return Theme::VAPOR_PURPLE;
        case 6: return Theme::WHITE;
        default: return fallback;
    }
}

static void drawFavStar(TFT_eSPI& t, int cx, int cy, int r, uint16_t col) {
    int px[10], py[10];
    for (int i = 0; i < 10; i++) {
        const float a = -1.5707963f + (float)i * 0.6283185f;
        const float rr = (i & 1) ? r * 0.42f : (float)r;
        px[i] = cx + (int)(rr * cosf(a));
        py[i] = cy + (int)(rr * sinf(a));
    }
    for (int i = 0; i < 10; i++)
        t.fillTriangle(cx, cy, px[i], py[i], px[(i + 1) % 10], py[(i + 1) % 10], col);
}

static const char* colorName(uint8_t c) {
    switch (c) {
        case 1: return "CYAN";
        case 2: return "GREEN";
        case 3: return "AMBER";
        case 4: return "PINK";
        case 5: return "PURPLE";
        case 6: return "WHITE";
        default: return "DEFAULT";
    }
}

void uiLogTick(TFT_eSPI& t, uint32_t now, const DetectionEngine& eng, int scrollOffset,
               bool confirmPending, const char* confirmLabel,
               bool infoPending, const char* infoTypeName, const char* infoText,
               bool confirmWatched, bool confirmHunted, bool confirmIgnored,
               bool filterOpen) {
    int w = t.width();
    int h = t.height();

    Theme::ButtonBarGeom bar = Theme::computeButtonBar(w, h);
    const int bodyTop    = logListTop();
    const int bodyBottom = bar.y - 4;
    const int bodyH      = bodyBottom - bodyTop;


    // Body -- whatever background style CLEAR is showing, drawn at
    // reduced strength behind the list, same treatment Settings' body
    // got (see Theme::dimPaletteForOverlay()'s comment). Rows never had
    // a full-row fillRect of their own to begin with (just a
    // drawFastHLine separator plus per-field two-arg setTextColor()
    // calls, which already erase their own glyph cells against
    // Theme::BG), so this drops in with no further changes needed.
    Theme::Palette saved = Theme::dimPaletteForOverlay(179);
        // The background starts at the TOP OF THE SCREEN, not at the body's own
    // top. Those first sixteen rows used to be the title bar's; nothing owns
    // them now except the two corner buttons, which draw their own opaque
    // boxes over whatever is behind them. Leaving the animation to start
    // below them left a flat dead strip across the top of this screen --
    // the same relic CLEAR had, and the same fix.
    //
    // Only the BACKGROUND moves. Everything else on this screen still
    // begins where it did, so no content shifts.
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
        case Settings::Background::SYNTHWAVE: Theme::drawSynthwave(t, now, bgTop, bodyBottom); break;
        case Settings::Background::ALLEY:     Theme::drawAlley(t, now, bgTop, bodyBottom); break;
        // Fills rather than skips -- see the note in drawActiveBackground.
        case Settings::Background::BLACK:      t.fillRect(0, bgTop, t.width(), bodyBottom - bgTop, Theme::BG); break;
        default:                               Theme::drawDigitalRain(t, now, bgTop, bodyBottom, true); break;
    }
    Theme::restorePalette(saved);
    // Title bar
    char title[40];
    if (libTab()) snprintf(title, sizeof(title), Theme::compact() ? ">> DEV LIB (%u) <<" : ">> DEVICE LIBRARY (%u) <<", (unsigned)uiLogRowCount(eng));
    else          snprintf(title, sizeof(title), ">> LOG  (%u) <<", (unsigned)uiLogRowCount(eng));
    Theme::drawTitleBar(t, title);
    drawTabStrip(t, w);
    drawFilterStrip(t, w);
    if (libTab()) drawSortStrip(t, w);

    const uint16_t count = uiLogRowCount(eng);

    if (count == 0) {
        // Make the empty state impossible to mistake for a broken screen.
        float pulse = 0.55f + 0.45f * sinf((float)(now % 2000) / 2000.0f * 6.2831853f);
        uint16_t col = Theme::blend(Theme::GREEN, Theme::CYAN, (uint16_t)(pulse * 200.0f));
        t.setTextSize(3);
        t.setTextColor(col, Theme::BG);
        const char* msg = libTab() ? "LIBRARY EMPTY" : "LOG EMPTY";
        int mw = t.textWidth(msg);
        t.setCursor((w - mw) / 2, bodyTop + bodyH / 3);
        t.print(msg);

        t.setTextSize(1);
        t.setTextColor(Theme::CYAN, Theme::BG);
        const char* sub = "no detections yet";
        int sw = t.textWidth(sub);
        t.setCursor((w - sw) / 2, bodyTop + bodyH / 3 + 35);
        t.print(sub);

        Theme::drawButtonBar(t, ButtonId::LOG, Theme::ButtonBarMode::LOG);
        if (filterOpen)          drawFilterPanel(t, w, h);
        else if (infoPending)    Theme::drawInfoPanel(t, w, h, now, infoTypeName, infoText);
        else if (confirmPending) drawConfirmPanel(t, w, h, confirmLabel, confirmWatched, confirmHunted, confirmIgnored);
        return;
    }

    // Row height derived from the actual rendered text heights, not a
    // guessed constant -- the size-2 type label is 16px tall, but the
    // MAC/RSSI/hits line below it used to start at a fixed y+14,
    // running the two lines into each other (confirmed on real
    // hardware: the label's bottom smeared into the MAC line above
    // it).
    // fontHeight() with NO argument -- fontHeight(int) takes a font
    // INDEX (2 means "built-in font #2", not "current font at size
    // 2"), which was silently querying an unrelated font's metrics
    // instead of the GLCD font actually being drawn here.
    t.setTextSize(2);
    int nameH = t.fontHeight();
    Theme::bodyFontOn(t);
    int detailH = t.fontHeight();
    Theme::bodyFontOff(t);
    int detailY, rowH;
    rowLayout(t, bodyTop, detailY, rowH);     // the hit test's numbers, exactly
    const int topPad = detailY - nameH;

    uiClampScroll(g_scroll, count, bodyH, rowH);
    int y = bodyTop;
    int idx = g_scroll;
    int max = (bodyH / rowH);

    for (int i = 0; i < max && idx < count; i++, idx++) {
        const Detection* d = uiLogRow(eng, idx);
        if (!d) break;
        // The card: Settings' row panel, so the two screens are one family.
        // It also puts a solid ground under the text, which the synthwave
        // sun used to shine through.
        Theme::drawListRowPanel(t, w, y, rowH);
        if (Theme::compact()) {
            const bool kept = d->restored;
            const uint16_t dim = Theme::W95_SHADOW;
            t.setTextSize(1);
            const int ty = y + detailY;
            t.setTextColor(kept ? dim : Theme::colorFor(d->type), Theme::BG);
            t.setCursor(6, ty);
            t.print(detectionTypeName(d->type));
            char ts[12];
            if (d->restored) Clock::formatEpochStamp(d->firstSeen, ts, sizeof(ts));
            else             Clock::formatStamp(d->firstSeen, ts, sizeof(ts));
            const int tsX = w - 10 - t.textWidth(ts);
            t.setTextColor(kept ? dim : Theme::VAPOR_PINK, Theme::BG);
            t.setCursor(tsX, ty);
            t.print(ts);
            char rs[8];
            snprintf(rs, sizeof rs, "%d", d->rssi);
            const int rsX = tsX - 6 - t.textWidth("-100");
            t.setTextColor(kept ? dim : Theme::CYAN, Theme::BG);
            t.setCursor(rsX + t.textWidth("-100") - t.textWidth(rs), ty);
            t.print(rs);
                        // The nickname, or the regulars' name, or the device's own name,
            // or the address's tail.
            char nm[40], pv[40];
            const char* nick = DeviceMeta::nicknameFor(d->mac);
            const bool fav = DeviceMeta::isFavorite(d->mac);
            const char* reg = nick ? nullptr : Regulars::nameFor(d->mac);
            if (nick)            snprintf(nm, sizeof nm, "%s", nick);
            else if (reg)        snprintf(nm, sizeof nm, "%s", reg);
            else if (d->name[0]) snprintf(nm, sizeof nm, "%s", Privacy::name(d->name, pv, sizeof pv));
            else { char mac[24]; Privacy::mac(mac, sizeof mac, d->mac); const size_t ml = strlen(mac);
                   snprintf(nm, sizeof nm, "%s", ml > 8 ? mac + ml - 8 : mac); }
            if (IgnoreList::contains(d->mac)) { char tmp[40]; snprintf(tmp, sizeof tmp, "(IGN) %s", nm); snprintf(nm, sizeof nm, "%s", tmp); }
#if defined(SQW_SMALL)
            // After the type, whichever is wider: GOOGLE_TAG ran into the name.
            int typeW = t.textWidth(detectionTypeName(d->type));
            if (typeW < t.textWidth("EVIL TWIN")) typeW = t.textWidth("EVIL TWIN");
            const int nx = 6 + typeW + 6, nmax = rsX - 6 - nx;
#else
            const int nx = 6 + t.textWidth("EVIL TWIN") + 6, nmax = rsX - 6 - nx;
#endif
            const int starW = fav ? 12 : 0;
            while (nm[0] && t.textWidth(nm) > nmax - starW) nm[strlen(nm) - 1] = '\0';
            if (fav) drawFavStar(t, nx + 5, ty + t.fontHeight() / 2, 5, kept ? dim : Theme::AMBER);
            const uint16_t ncol = deviceNameColor(d->mac, reg || nick ? Theme::VAPOR_PINK : Theme::WHITE);
            t.setTextColor(kept ? dim : ncol, Theme::BG);
            t.setCursor(nx + starW, ty);
            t.print(nm);
            y += rowH;
            continue;
        }

        // A row the black box kept from an earlier boot is drawn faded: it
        // is history, and it sat beside live rows looking exactly like one.
        const bool kept = d->restored;
        const uint16_t dim = Theme::W95_SHADOW;

        // Type label (colored), in the system font whatever the row before
        // left behind.
        Theme::bodyFontOff(t);
        t.setTextSize(2);
        t.setTextColor(kept ? dim : Theme::colorFor(d->type), Theme::BG);
        t.setCursor(8, y + topPad);
        t.print(detectionTypeName(d->type));
        const int labelEnd = 8 + t.textWidth(detectionTypeName(d->type));

        // MAC + RSSI line, in the body font (the system font at size 1
        // everywhere but the large panels).
        Theme::bodyFontOn(t);
        t.setTextColor(kept ? dim : Theme::WHITE, Theme::BG);
        char mac[24];
        Privacy::mac(mac, sizeof mac, d->mac);
        t.setCursor(8, y + detailY);
        t.print(mac);

        // RSSI — MAC above runs "XX:XX:XX:XX:XX:XX" (17 chars, 102px
        // in the system font) starting from x=8, so this column can't
        // start before ~114 without drawing on top of it. Measured, so the
        // body font's wider digits move the columns with them: 116 and 168
        // in the system font, as they always were.
        const int rssiX = 8 + t.textWidth("00:00:00:00:00:00") + 6;
        const int hitsX = rssiX + t.textWidth("-100dBm") + 10;
        t.setTextColor(kept ? dim : Theme::CYAN, Theme::BG);
        t.setCursor(rssiX, y + detailY);
        t.printf("%ddBm", d->rssi);
        // Closer or further since a couple of seconds ago, for a row that is
        // actually here: green up for nearer, red down for further, nothing
        // for the few dB of wobble a still device makes. The same arrow, and
        // the same deadband, as the raw scan's NEARBY list.
        if (!kept && d->active) {
            const int delta = (int)d->rssi - (int)d->prevRssi;
            const int ax = rssiX + t.textWidth("-100dBm") + 3, ay = y + detailY + (detailH - 7) / 2;
            if (delta >= 4)       t.fillTriangle(ax, ay + 6, ax + 6, ay + 6, ax + 3, ay, Theme::GREEN);
            else if (delta <= -4) t.fillTriangle(ax, ay, ax + 6, ay, ax + 3, ay + 6, Theme::RED);
        }

        // Hits
        t.setTextColor(kept ? dim : Theme::VAPOR_PURPLE, Theme::BG);
        t.setCursor(hitsX, y + detailY);
        char hitsTxt[8];
        snprintf(hitsTxt, sizeof hitsTxt, "x%u", d->hits);
        t.print(hitsTxt);
        const int hitsEnd = hitsX + t.textWidth(hitsTxt);

        // An ignored device says so on its row (issue #18): a grey tag at the
        // end of the detail line, IGNORED where it fits and IGN where the
        // screen is narrow. Grey, because an ignored device is one that has
        // been told to be quiet.
        if (IgnoreList::contains(d->mac)) {
            const char* tag = "IGNORED";
            if (w - 14 - t.textWidth(tag) - 4 < hitsEnd + 6) tag = "IGN";
            const int tw2 = t.textWidth(tag) + 4;
            const int tx  = w - 14 - tw2;
            if (tx >= hitsEnd + 6) {
                t.fillRoundRect(tx, y + detailY - 1, tw2, detailH + 1, 2, Theme::W95_SHADOW);
                t.setTextColor(Theme::WHITE, Theme::W95_SHADOW);
                t.setCursor(tx + 2, y + detailY);
                t.print(tag);
            }
        }

        // Timestamp (right edge)
        // Wall-clock once somebody has set it, minutes-since-boot until
        // then -- which is what this column always was. A row reading
        // "71581:47" was 71581 minutes of uptime, technically an ordering
        // and nothing more.
        char ts[12];
        // A row the black box kept from an earlier boot carries its
        // wall-clock second instead of a millis() stamp.
        if (d->restored) Clock::formatEpochStamp(d->firstSeen, ts, sizeof(ts));
        else             Clock::formatStamp(d->firstSeen, ts, sizeof(ts));
        int tw = t.textWidth(ts);
        t.setTextColor(kept ? dim : Theme::VAPOR_PINK, Theme::BG);
        t.setCursor(w - tw - 14, y + topPad);
        t.print(ts);

        // The device's own name, in the gap between the type label and the
        // timestamp. Detection has carried this field all along and nothing
        // ever drew it, so a Flipper called "Ozzyx", a Pwnagotchi's name,
        // an iBeacon's deployment and a drone's serial were all being
        // captured and then thrown away at the last step.
        //
        // Truncated to whatever actually fits rather than clipped by the
        // driver: the timestamp is drawn already and text written past it
        // would land on top of it. Two characters of margin at each end
        // keep the columns visibly separate at a glance.
        // A regular's neighbour-name comes first, in pink, then whatever the
        // device calls itself. "Gary" on its own when it calls itself nothing.
        const char* nick = DeviceMeta::nicknameFor(d->mac);
        const bool fav = DeviceMeta::isFavorite(d->mac);
        const char* reg = nick ? nullptr : Regulars::nameFor(d->mac);
        if (d->name[0] || reg || nick) {
            const int nameX   = labelEnd + 8;
            const int starW   = fav ? 12 : 0;
            const int nameMax = (w - tw - 14) - 6 - nameX - starW;
            if (nameMax > 0) {
                char nm[sizeof(d->name) + 16];
                char pv[40];
                const char* own = Privacy::name(d->name, pv, sizeof pv);
                if (nick && d->name[0]) snprintf(nm, sizeof nm, "%s: %s", nick, own);
                else if (nick)         snprintf(nm, sizeof nm, "%s", nick);
                else if (reg && d->name[0]) snprintf(nm, sizeof nm, "%s: %s", reg, own);
                else if (reg)          snprintf(nm, sizeof nm, "%s", reg);
                else                   snprintf(nm, sizeof nm, "%s", own);
                while (nm[0] && t.textWidth(nm) > nameMax) nm[strlen(nm) - 1] = '\0';
                if (nm[0]) {
                    // Centred against the size-2 type label beside it.
                    // Sharing its top edge would leave the small text
                    // hanging off the cap height of the big text.
                    const int ny = y + topPad + (nameH - detailH) / 2;
                    if (fav) drawFavStar(t, nameX + 5, ny + detailH / 2, 5, kept ? dim : Theme::AMBER);
                    const uint16_t ncol = deviceNameColor(d->mac, reg || nick ? Theme::VAPOR_PINK : Theme::WHITE);
                    t.setTextColor(kept ? dim : ncol, Theme::BG);
                    t.setCursor(nameX + starW, ny);
                    t.print(nm);
                }
            }
        }

        y += rowH;
    }
    Theme::bodyFontOff(t);

    // Wide scrollbar on the right edge: drag it to jump through the list.
    drawLogScrollbar(t, w, bodyTop, bodyH, count, max);

    // Bottom soft buttons
    Theme::drawButtonBar(t, ButtonId::LOG, Theme::ButtonBarMode::LOG);

    if (filterOpen)          drawFilterPanel(t, w, h);
    else if (infoPending)    Theme::drawInfoPanel(t, w, h, now, infoTypeName, infoText);
    else if (confirmPending) drawConfirmPanel(t, w, h, confirmLabel, confirmWatched, confirmHunted, confirmIgnored);
}

// ---- nickname / star / colour editor ---------------------------------------
// A full-screen overlay over the LOG list. Long-press a DEVICE LIBRARY row to
// open it. The readout edits the nickname; STAR and COLOR take effect at once.
static bool    s_rnOpen = false;
static uint8_t s_rnMac[6];
static char    s_rnBuf[DeviceMeta::NICK_MAX + 1];
static uint8_t s_rnLen = 0;

static const char* const RN_KEYS[] = {
    "A","B","C","D","E","F","G",
    "H","I","J","K","L","M","N",
    "O","P","Q","R","S","T","U",
    "V","W","X","Y","Z","0","1",
    "2","3","4","5","6","7","8",
    "9","SPACE","DEL","CLR","CANCEL","OK",""
};
static const int RN_KEY_N = (int)(sizeof(RN_KEYS) / sizeof(RN_KEYS[0]));

struct RnLayout {
    int px, py, pw, ph;
    int rdY, rdH;
    int btnY, btnH, starX, starW, colX, colW;
    int gx, gy, cw, ch, cgap;
};

static int s_rnW = 320, s_rnH = 240;

static void rnLayout(int w, int h, RnLayout& L) {
    const int pad = 4;
    L.px = 4; L.py = 4; L.pw = w - 8; L.ph = h - 8;
    L.rdY = L.py + pad;
    L.rdH = Theme::compact() ? 14 : 20;
    L.btnY = L.rdY + L.rdH + 4;
    L.btnH = Theme::compact() ? 14 : 20;
    L.starX = L.px + pad;
    L.starW = (L.pw - 3 * pad) / 2;
    L.colX = L.starX + L.starW + pad;
    L.colW = L.starW;
    L.gx = L.px + pad;
    L.gy = L.btnY + L.btnH + 4;
    L.cgap = 2;
    L.cw = (L.pw - 2 * pad - 6 * L.cgap) / 7;
    const int avail = (L.py + L.ph - pad) - L.gy;
    L.ch = (avail - 5 * L.cgap) / 6;
}

void uiLogRenameStart(const uint8_t* mac) {
    memcpy(s_rnMac, mac, 6);
    const char* cur = DeviceMeta::nicknameFor(mac);
    s_rnLen = 0;
    s_rnBuf[0] = '\0';
    if (cur) {
        while (s_rnLen < DeviceMeta::NICK_MAX && cur[s_rnLen]) {
            s_rnBuf[s_rnLen] = cur[s_rnLen];
            s_rnLen++;
        }
        s_rnBuf[s_rnLen] = '\0';
    }
    s_rnOpen = true;
}

bool uiLogRenameOpen() { return s_rnOpen; }

void uiLogRenameTick(TFT_eSPI& t, uint32_t now) {
    if (!s_rnOpen) return;
    const int w = t.width(), h = t.height();
    s_rnW = w; s_rnH = h;
    RnLayout L;
    rnLayout(w, h, L);
    Theme::Palette saved = Theme::dimPaletteForOverlay(110);
    t.fillRect(L.px, L.py, L.pw, L.ph, Theme::BG);
    t.drawRect(L.px, L.py, L.pw, L.ph, Theme::PURPLE);

    // Readout
    t.fillRect(L.px + 4, L.rdY, L.pw - 8, L.rdH, Theme::BLACK);
    t.drawRect(L.px + 4, L.rdY, L.pw - 8, L.rdH, Theme::GREEN);
    t.setTextWrap(false);
    t.setTextSize(Theme::compact() ? 1 : 2);
    const bool hasNick = DeviceMeta::nicknameFor(s_rnMac) != nullptr;
    const uint16_t ncol = deviceNameColor(s_rnMac, Theme::WHITE);
    t.setTextColor(ncol, Theme::BLACK);
    char shown[DeviceMeta::NICK_MAX + 2];
    snprintf(shown, sizeof shown, "%s%s", s_rnBuf[0] ? s_rnBuf : (hasNick ? "" : "NAME"), ((now / 400) % 2) ? "_" : " ");
    int tx = L.px + 8;
    if (t.textWidth(shown) > L.pw - 16) tx = L.px + L.pw - 8 - t.textWidth(shown);
    t.setCursor(tx, L.rdY + (L.rdH - t.fontHeight()) / 2);
    t.print(shown);

    // STAR and COLOR buttons
    const bool fav = DeviceMeta::isFavorite(s_rnMac);
    Theme::drawButton(t, L.starX, L.btnY, L.starW, L.btnH, fav ? "UNSTAR" : "STAR", fav);
    char colLbl[20];
    snprintf(colLbl, sizeof colLbl, "COLOR: %s", colorName(DeviceMeta::colorFor(s_rnMac)));
    Theme::drawButton(t, L.colX, L.btnY, L.colW, L.btnH, colLbl, false);

    // Keys
    for (int i = 0; i < RN_KEY_N; i++) {
        const char* k = RN_KEYS[i];
        if (!k[0]) continue;
        const int cx = L.gx + (i % 7) * (L.cw + L.cgap);
        const int cy = L.gy + (i / 7) * (L.ch + L.cgap);
        const bool special = strlen(k) > 1;
        t.fillRect(cx, cy, L.cw, L.ch, special ? Theme::W95_SHADOW : Theme::BG);
        t.drawRect(cx, cy, L.cw, L.ch, Theme::PURPLE);
        t.setTextSize(1);
        if (!special && L.cw >= 18 && L.ch >= 18) t.setTextSize(2);
        while (t.textWidth(k) > L.cw - 3) t.setTextSize(1);
        t.setTextColor(special ? Theme::AMBER : Theme::WHITE, special ? Theme::W95_SHADOW : Theme::BG);
        t.setCursor(cx + (L.cw - t.textWidth(k)) / 2, cy + (L.ch - t.fontHeight()) / 2);
        t.print(k);
    }
    Theme::restorePalette(saved);
}

bool uiLogRenameTap(int x, int y, uint32_t now) {
    (void)now;
    if (!s_rnOpen) return false;
    RnLayout L;
    rnLayout(s_rnW, s_rnH, L);
    if (x >= L.starX && x <= L.starX + L.starW && y >= L.btnY && y <= L.btnY + L.btnH) {
        DeviceMeta::toggleFavorite(s_rnMac);
        return true;
    }
    if (x >= L.colX && x <= L.colX + L.colW && y >= L.btnY && y <= L.btnY + L.btnH) {
        DeviceMeta::cycleColor(s_rnMac);
        return true;
    }
    for (int i = 0; i < RN_KEY_N; i++) {
        const char* k = RN_KEYS[i];
        if (!k[0]) continue;
        const int cx = L.gx + (i % 7) * (L.cw + L.cgap);
        const int cy = L.gy + (i / 7) * (L.ch + L.cgap);
        if (x < cx || x > cx + L.cw || y < cy || y > cy + L.ch) continue;
        if (!strcmp(k, "SPACE")) {
            if (s_rnLen < DeviceMeta::NICK_MAX) { s_rnBuf[s_rnLen++] = ' '; s_rnBuf[s_rnLen] = '\0'; }
        } else if (!strcmp(k, "DEL")) {
            if (s_rnLen) s_rnBuf[--s_rnLen] = '\0';
        } else if (!strcmp(k, "CLR")) {
            s_rnLen = 0; s_rnBuf[0] = '\0';
        } else if (!strcmp(k, "CANCEL")) {
            s_rnOpen = false;
        } else if (!strcmp(k, "OK")) {
            DeviceMeta::setNickname(s_rnMac, s_rnBuf);
            s_rnOpen = false;
        } else if (s_rnLen < DeviceMeta::NICK_MAX) {
            s_rnBuf[s_rnLen++] = k[0];
            s_rnBuf[s_rnLen] = '\0';
        }
        return true;
    }
    return true;
}

void uiLogRenameKey(char c) {
    if (!s_rnOpen) return;
    if (c == '\r') c = '\n';
    if (c == '\b' || c == 0x7F) {
        if (s_rnLen) s_rnBuf[--s_rnLen] = '\0';
        return;
    }
    if (c == '\n') {
        DeviceMeta::setNickname(s_rnMac, s_rnBuf);
        s_rnOpen = false;
        return;
    }
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ')) return;
    if (s_rnLen >= DeviceMeta::NICK_MAX) return;
    s_rnBuf[s_rnLen++] = c;
    s_rnBuf[s_rnLen] = '\0';
}
