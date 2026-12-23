// SquachWatch-CYD — boot splash implementation
//
// A plain black screen: "larpOS" in white, a random cat photo floating
// gently beneath it, and a random message from include/boot_messages.h
// under the cat. main.cpp still overlays the crash card on top if the
// last boot died.
#include "ui_boot.h"
#include "cat_sprites.h"
#include "boot_messages.h"
#include <math.h>
#include <ctype.h>

// Chosen once per boot in uiBootInit().
static int s_catIndex = 0;
static int s_msgIndex = 0;
static bool s_seeded = false;
static char s_footer[64] = "";

void uiBootSetFooter(const char* text) {
    if (!text) text = "";
    snprintf(s_footer, sizeof(s_footer), "%s", text);
}

// True if hay contains needle, ignoring ASCII case.
static bool containsNoCase(const char* hay, const char* needle) {
    if (!hay || !needle || !needle[0]) return false;
    const size_t nl = strlen(needle);
    for (const char* p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return true;
    }
    return false;
}

void uiBootInit(TFT_eSPI& t) {
    if (!s_seeded) {
    s_seeded = true;
    s_msgIndex = (BOOT_MESSAGE_COUNT > 0) ? (int)random(0, BOOT_MESSAGE_COUNT) : 0;
    // A message can force its own cat (see BOOT_CAT_RULES in boot_messages.h).
    s_catIndex = -1;
    if (BOOT_MESSAGE_COUNT > 0) {
        const char* msg = BOOT_MESSAGES[s_msgIndex];
        for (int r = 0; r < BOOT_CAT_RULE_COUNT && s_catIndex < 0; r++) {
            if (!containsNoCase(msg, BOOT_CAT_RULES[r].match)) continue;
            for (int i = 0; i < CAT_SPRITE_COUNT; i++) {
                if (CAT_SPRITES[i] == BOOT_CAT_RULES[r].cat) { s_catIndex = i; break; }
            }
        }
    }
    if (s_catIndex < 0)
        s_catIndex = (CAT_SPRITE_COUNT > 0) ? (int)random(0, CAT_SPRITE_COUNT) : 0;
    }
    t.fillRect(0, 0, t.width(), t.height(), 0x0000);
}

// Split the message into at most two lines that fit the screen width.
// Returns the number of lines (1 or 2).
static int wrapBootMessage(TFT_eSPI& t, const char* msg, char lines[2][64]) {
    const int maxW = t.width() - 8;
    lines[0][0] = lines[1][0] = '\0';
    if (t.textWidth(msg) <= maxW) {
        snprintf(lines[0], 64, "%s", msg);
        return 1;
    }
    // Find the last space that keeps the first line inside maxW.
    int n = (int)strlen(msg);
    int split = -1;
    for (int i = 0; i < n && i < 63; i++) {
        if (msg[i] != ' ') continue;
        char tmp[64];
        int len = i < 63 ? i : 63;
        memcpy(tmp, msg, len);
        tmp[len] = '\0';
        if (t.textWidth(tmp) <= maxW) split = i;
    }
    if (split <= 0) {
        // No good space: hard cut at the width limit.
        int k = 0;
        while (k < n - 1 && k < 62) {
            char tmp[65];
            memcpy(tmp, msg, k + 1);
            tmp[k + 1] = '\0';
            if (t.textWidth(tmp) > maxW) break;
            k++;
        }
        memcpy(lines[0], msg, k);
        lines[0][k] = '\0';
        snprintf(lines[1], 64, "%s", msg + k);
        return 2;
    }
    memcpy(lines[0], msg, split);
    lines[0][split] = '\0';
    snprintf(lines[1], 64, "%s", msg + split + 1);
    return (lines[1][0] != '\0') ? 2 : 1;
}

void uiBootTick(TFT_eSPI& t, uint32_t now) {
    const int w = t.width();
    const int h = t.height();

    // Clear to black every frame: the cat bobs, so its old position has
    // to be erased.
    t.fillRect(0, 0, w, h, 0x0000);

    // Built-in font: "larpOS" has lowercase letters, which the Bangers
    // headline font does not cover.
    const int ts = (w >= 400) ? 6 : 4;              // text scale
    const int textH = 8 * ts;                       // built-in font line height
    const int gap = 12;

    // Fit the cat sprite to the screen, keeping its 4:3 aspect ratio.
    int dispW = CAT_SPRITE_W, dispH = CAT_SPRITE_H;
    if (dispW > w - 8) {
        dispW = w - 8;
        dispH = dispW * CAT_SPRITE_H / CAT_SPRITE_W;
    }

    // Message: two lines of built-in font, drawn below the cat.
    t.setTextSize(1);
    char msgLines[2][64];
    const char* msg = (BOOT_MESSAGE_COUNT > 0) ? BOOT_MESSAGES[s_msgIndex % BOOT_MESSAGE_COUNT] : "";
    const int msgLinesN = wrapBootMessage(t, msg, msgLines);
    const int msgLineH = 10;
    const int msgH = msgLinesN * msgLineH;

    const int total = textH + gap + dispH + gap + msgH;
    const int top = (h - total) / 2 - 4;            // room for the bob

    t.setTextSize(ts);
    t.setTextColor(0xFFFF);
    const char* title = "larpOS";
    const int tw = t.textWidth(title);
    t.setCursor((w - tw) / 2, top);
    t.print(title);
    t.setTextSize(1);

    // Gentle up-and-down float, about +/-4 px on a 2.4s period.
    const int bob = (int)(sinf((float)now * 0.0026f) * 4.0f);
    const int lx = (w - dispW) / 2;
    const int ly = top + textH + gap + bob;
    const uint16_t* sprite = (CAT_SPRITE_COUNT > 0) ? CAT_SPRITES[s_catIndex % CAT_SPRITE_COUNT] : nullptr;
    if (sprite) {
        for (int j = 0; j < dispH; j++) {
            const int sy = j * CAT_SPRITE_H / dispH;
            const uint16_t* row = &sprite[sy * CAT_SPRITE_W];
            const int y = ly + j;
            if (y < 0 || y >= h) continue;
            for (int i = 0; i < dispW; i++) {
                const int x = lx + i;
                if (x < 0 || x >= w) continue;
                t.drawPixel(x, y, row[i * CAT_SPRITE_W / dispW]);
            }
        }
    }

    // Message under the cat (does not bob, so it stays readable).
    t.setTextColor(0xC618);  // light grey
    const int my0 = top + textH + gap + dispH + gap;
    for (int i = 0; i < msgLinesN; i++) {
        const int mw = t.textWidth(msgLines[i]);
        t.setCursor((w - mw) / 2, my0 + i * msgLineH);
        t.print(msgLines[i]);
    }

    // Optional status line at the very bottom of the screen.
    if (s_footer[0]) {
        t.setTextSize(1);
        t.setTextColor(0xC618);
        char fLines[2][64];
        const int fN = wrapBootMessage(t, s_footer, fLines);
        const int fy0 = h - fN * msgLineH - 2;
        for (int i = 0; i < fN; i++) {
            const int fw = t.textWidth(fLines[i]);
            t.setCursor((w - fw) / 2, fy0 + i * msgLineH);
            t.print(fLines[i]);
        }
    }
}

bool uiBootDone(uint32_t startMs, uint32_t holdMs) {
    return (millis() - startMs) >= holdMs;
}
