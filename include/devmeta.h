// SquachWatch-CYD — per-device nickname, favourite star and name colour.
//
// One small NVS blob, keyed by MAC. A nickname can be set from the DEVICE
// LIBRARY tab; an empty nickname clears it. The star and the colour index
// stay even when the device has no nickname.
#pragma once
#include <stdint.h>

namespace DeviceMeta {

static const uint8_t CAP      = 32;
static const uint8_t NICK_MAX = 20;
static const uint8_t COLOR_N  = 7;   // 0 = default, 1..6 = palette

void begin();

// nullptr when the device has no nickname.
const char* nicknameFor(const uint8_t* mac);
// An empty string clears the nickname. Persists at once.
bool setNickname(const uint8_t* mac, const char* name);

bool    isFavorite(const uint8_t* mac);
bool    toggleFavorite(const uint8_t* mac);   // returns the new state
uint8_t colorFor(const uint8_t* mac);         // 0 = default
void    cycleColor(const uint8_t* mac);       // 0 -> 1 -> ... -> 0

}  // namespace DeviceMeta
