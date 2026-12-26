// SquachWatch companion firmware -- a tiny 128x64 SSD1306 text display.
// Used on the Heltec WiFi LoRa 32 V2 (COMPANION_OLED); plain ESP32 boards
// without an OLED simply skip it. I2C only, no external library.
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <string.h>
#include "oled_font.h"

class Oled {
 public:
  bool begin(int sda, int scl, int rst, uint8_t addr = 0x3C) {
    addr_ = addr;
    Wire.begin(sda, scl);
    if (rst >= 0) {
      pinMode(rst, OUTPUT);
      digitalWrite(rst, LOW); delay(20);
      digitalWrite(rst, HIGH); delay(20);
    }
    static const uint8_t INIT[] = {
      0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
      0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0x2E, 0xAF
    };
    for (uint8_t c : INIT) cmd(c);
    Wire.beginTransmission(addr_);
    if (Wire.endTransmission() != 0) return false;
    clear(); flush();
    return true;
  }
  void clear() { memset(fb_, 0, sizeof fb_); }
  void pixel(int x, int y, bool on = true) {
    if (x < 0 || x >= 128 || y < 0 || y >= 64) return;
    if (on) fb_[y >> 3][x] |= (uint8_t)(1u << (y & 7));
    else    fb_[y >> 3][x] &= (uint8_t)~(1u << (y & 7));
  }
  void text(int x, int y, const char* s, uint8_t size = 1) {
    for (; *s; s++) { drawChar(x, y, *s, size); x += 6 * size; }
  }
  // A filled bar 0-100 %: outline, then the filled part from the left.
  void bar(int x, int y, int w, int h, int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    for (int yy = 0; yy < h; yy++)
      for (int xx = 0; xx < w; xx++) {
        const bool edge = yy == 0 || yy == h - 1 || xx == 0 || xx == w - 1;
        const bool on = edge || (xx - 1) * 100 < pct * (w - 2);
        pixel(x + xx, y + yy, on);
      }
  }
  void flush() {
    for (uint8_t page = 0; page < 8; page++) {
      cmd((uint8_t)(0xB0 | page)); cmd(0x00); cmd(0x10);
      Wire.beginTransmission(addr_);
      Wire.write(0x40);
      Wire.write(fb_[page], 128);
      Wire.endTransmission();
    }
  }
 private:
  uint8_t fb_[8][128] = {};
  uint8_t addr_ = 0x3C;
  void cmd(uint8_t c) {
    Wire.beginTransmission(addr_);
    Wire.write(0x00);
    Wire.write(c);
    Wire.endTransmission();
  }
  void drawChar(int x, int y, char ch, uint8_t size) {
    if (ch < 32 || ch > 126) ch = '?';
    const uint8_t* g = OLED_FONT[ch - 32];
    for (int col = 0; col < 5; col++) {
      const uint8_t bits = g[col];
      for (int row = 0; row < 8; row++) {
        if (!(bits & (1u << row))) continue;
        for (int dy = 0; dy < size; dy++)
          for (int dx = 0; dx < size; dx++) pixel(x + col * size + dx, y + row * size + dy);
      }
    }
  }
};
