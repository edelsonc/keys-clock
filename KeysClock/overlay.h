#pragma once
// Clock + weather overlay, blended into each block of video just before it goes
// to the screen. The ESP32 has no room for a full 480x320 frame buffer (307 KB),
// so only the text layer is kept in RAM: one 4-bit opacity value per pixel, 23 KB.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "fonts.h"

static const int SCREEN_W = 480, SCREEN_H = 320;
static const int OV_H = 96, OV_Y = SCREEN_H - OV_H;   // strip along the bottom
static uint8_t *ovText = nullptr;                      // SCREEN_W/2 * OV_H bytes

struct Weather {
  bool  valid;
  int   temp, high, low, wind, code;
  char  desc[20];
};

static int textWidth(const Font &f, const char *s) {
  int w = 0;
  for (; *s; s++) {
    uint8_t c = (uint8_t)*s;
    if (c >= f.first && c <= f.last) w += f.glyphs[c - f.first].adv;
  }
  return w;
}

// (x, baseline) in strip coordinates; returns the x after the last letter
static int drawText(const Font &f, int x, int baseline, const char *s, uint8_t strength = 15) {
  for (; *s; s++) {
    uint8_t c = (uint8_t)*s;
    if (c < f.first || c > f.last) continue;
    const Glyph &g = f.glyphs[c - f.first];
    const uint8_t *bits = f.data + g.offset;
    int stride = (g.w + 1) / 2;
    for (int row = 0; row < g.h; row++) {
      int py = baseline + g.yo + row;
      if (py < 0 || py >= OV_H) continue;
      for (int col = 0; col < g.w; col++) {
        int px = x + g.xo + col;
        if (px < 0 || px >= SCREEN_W) continue;
        uint8_t b = bits[row * stride + col / 2];
        uint8_t v = ((col & 1) ? (b & 15) : (b >> 4)) * strength / 15;
        uint8_t &d = ovText[(py * SCREEN_W + px) / 2];
        if (px & 1) { if (v > (d & 15)) d = (d & 0xF0) | v; }
        else        { if (v > (d >> 4)) d = (d & 0x0F) | (v << 4); }
      }
    }
    x += g.adv;
  }
  return x;
}

static void drawTextRight(const Font &f, int right, int baseline, const char *s, uint8_t strength = 15) {
  drawText(f, right - textWidth(f, s), baseline, s, strength);
}

static void renderOverlay(const char *hhmm, const char *ampm, const char *date,
                          const char *place, const Weather &w,
                          const char *problem = "Weather loading") {
  memset(ovText, 0, SCREEN_W / 2 * OV_H);
  int x = drawText(FontBig, 14, 62, hhmm);
  drawText(FontSmall, x + 5, 62, ampm);
  drawText(FontSmall, 16, 86, date, 13);

  char buf[48];
  const int R = SCREEN_W - 16;
  if (w.valid) {
    snprintf(buf, sizeof buf, "%d%c", w.temp, DEGREE);
    drawTextRight(FontMid, R, 40, buf);
    snprintf(buf, sizeof buf, "%s  %s", place, w.desc);
    drawTextRight(FontSmall, R, 64, buf);
    snprintf(buf, sizeof buf, "H %d%c  L %d%c  Wind %d mph", w.high, DEGREE, w.low, DEGREE, w.wind);
    drawTextRight(FontSmall, R, 86, buf, 13);
  } else {
    drawTextRight(FontSmall, R, 86, problem, 11);
  }
}

static inline uint16_t swap16(uint16_t v) { return (v << 8) | (v >> 8); }

// Blend the overlay into a block of big-endian RGB565 pixels at screen (x, y).
static void blendOverlay(uint16_t *px, int x, int y, int w, int h) {
  for (int row = 0; row < h; row++, px += w) {
    int oy = y + row - OV_Y;
    if (oy < 0 || oy >= OV_H) continue;
    // Darken behind the text, fading in from the top of the strip (32 = untouched)
    int keep = oy < 32 ? 32 - oy * 19 / 32 : 13;
    for (int col = 0; col < w; col++) {
      int sx = x + col;
      if (sx < 0 || sx >= SCREEN_W) continue;
      uint16_t v = swap16(px[col]);
      int r = (v >> 11) * keep >> 5, g = ((v >> 5) & 63) * keep >> 5, b = (v & 31) * keep >> 5;
      uint8_t t = ovText[(oy * SCREEN_W + sx) / 2];
      int a = (sx & 1) ? (t & 15) : (t >> 4);
      if (a) {
        r += (31 - r) * a / 15;
        g += (63 - g) * a / 15;
        b += (31 - b) * a / 15;
      }
      px[col] = swap16((r << 11) | (g << 5) | b);
    }
  }
}

// Plain dusk sky, shown until the clock is set (after that, see scene.h)
static uint16_t fallbackColor(int y) {
  static const uint8_t stop[][4] = {   // y/2, r, g, b
    {0, 24, 44, 92}, {55, 96, 92, 140}, {95, 236, 146, 104}, {104, 250, 196, 130},
    {105, 40, 92, 116}, {160, 10, 34, 56}};
  int i = 0, p = y / 2;
  while (i < 4 && p >= stop[i + 1][0]) i++;
  int span = stop[i + 1][0] - stop[i][0], t = y - 2 * stop[i][0];
  int c[3];
  for (int k = 0; k < 3; k++)
    c[k] = stop[i][k + 1] + (stop[i + 1][k + 1] - stop[i][k + 1]) * t / (2 * span);
  return swap16(((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3));
}

// WMO weather codes, as returned by Open-Meteo
static const char *weatherText(int code, bool day) {
  if (code == 0)  return day ? "Sunny" : "Clear";
  if (code == 1)  return day ? "Mostly sunny" : "Mostly clear";
  if (code == 2)  return "Partly cloudy";
  if (code == 3)  return "Overcast";
  if (code <= 48) return "Fog";
  if (code <= 57) return "Drizzle";
  if (code <= 67) return "Rain";
  if (code <= 77) return "Snow";
  if (code <= 82) return "Showers";
  if (code <= 86) return "Snow showers";
  return "Thunderstorms";
}
