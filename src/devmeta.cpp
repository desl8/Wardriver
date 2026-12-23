// SquachWatch-CYD — per-device nickname, favourite and colour. See devmeta.h.
#include "devmeta.h"
#include <Preferences.h>
#include <string.h>
#include <stdio.h>

namespace DeviceMeta {

namespace {

struct __attribute__((packed)) Entry {
    uint8_t mac[6];
    char    name[NICK_MAX + 1];
    uint8_t color;
    uint8_t star;
};

Entry s_e[CAP];
bool  s_began = false;
Preferences s_prefs;
const char* NS  = "devmeta";
const char* KEY = "tab";

void load() {
    memset(s_e, 0, sizeof s_e);
    s_prefs.begin(NS, false);
    size_t have = s_prefs.getBytesLength(KEY);
    if (have > sizeof s_e) have = sizeof s_e;
    if (have >= sizeof(Entry)) s_prefs.getBytes(KEY, s_e, have - have % sizeof(Entry));
}

void save() { s_prefs.putBytes(KEY, s_e, sizeof s_e); }

int find(const uint8_t* mac) {
    for (uint8_t i = 0; i < CAP; i++)
        if (memcmp(s_e[i].mac, mac, 6) == 0) return i;
    return -1;
}

bool used(uint8_t i) {
    return s_e[i].name[0] || s_e[i].star || s_e[i].color;
}

// Finds the entry, or takes a free one; when the table is full the last slot
// is reused (oldest by assignment order, good enough for a short list).
int ensure(const uint8_t* mac) {
    int i = find(mac);
    if (i >= 0) return i;
    for (uint8_t k = 0; k < CAP; k++) {
        if (!used(k)) {
            memset(&s_e[k], 0, sizeof(Entry));
            memcpy(s_e[k].mac, mac, 6);
            return k;
        }
    }
    i = CAP - 1;
    memset(&s_e[i], 0, sizeof(Entry));
    memcpy(s_e[i].mac, mac, 6);
    return i;
}

void dropIfEmpty(int i) {
    if (i >= 0 && !used((uint8_t)i)) memset(&s_e[i], 0, sizeof(Entry));
}

}  // namespace

void begin() {
    if (s_began) return;
    load();
    s_began = true;
}

const char* nicknameFor(const uint8_t* mac) {
    if (!s_began) begin();
    const int i = find(mac);
    if (i < 0 || !s_e[i].name[0]) return nullptr;
    s_e[i].name[NICK_MAX] = '\0';
    return s_e[i].name;
}

bool setNickname(const uint8_t* mac, const char* name) {
    if (!s_began) begin();
    int i = find(mac);
    if ((!name || !name[0]) && i < 0) return true;
    if (!name || !name[0]) {
        s_e[i].name[0] = '\0';
        dropIfEmpty(i);
        save();
        return true;
    }
    i = ensure(mac);
    size_t n = 0;
    while (n < NICK_MAX && name[n]) { s_e[i].name[n] = name[n]; n++; }
    s_e[i].name[n] = '\0';
    save();
    return true;
}

bool isFavorite(const uint8_t* mac) {
    if (!s_began) begin();
    const int i = find(mac);
    return i >= 0 && s_e[i].star != 0;
}

bool toggleFavorite(const uint8_t* mac) {
    if (!s_began) begin();
    int i = find(mac);
    if (i < 0) i = ensure(mac);
    s_e[i].star = s_e[i].star ? 0 : 1;
    const bool on = s_e[i].star != 0;
    dropIfEmpty(i);
    save();
    return on;
}

uint8_t colorFor(const uint8_t* mac) {
    if (!s_began) begin();
    const int i = find(mac);
    return (i >= 0 && s_e[i].color < COLOR_N) ? s_e[i].color : 0;
}

void cycleColor(const uint8_t* mac) {
    if (!s_began) begin();
    int i = find(mac);
    if (i < 0) i = ensure(mac);
    s_e[i].color = (uint8_t)((s_e[i].color + 1) % COLOR_N);
    dropIfEmpty(i);
    save();
}

}  // namespace DeviceMeta
