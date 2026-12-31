#pragma once
// Touch gestures, and the big dim clock used by night mode.
#include "overlay.h"

enum Gesture : uint8_t { NO_TOUCH, TAP, HOLD };

// Only needs to know whether the screen is being pressed, so there is nothing to calibrate.
class TouchReader {
  bool pressed = false, held = false;
  uint32_t since = 0, lastSame = 0;
 public:
  Gesture update(bool down, uint32_t now) {
    if (down == pressed) lastSame = now;
    if (now - lastSame >= 40) {              // ignore flickers shorter than 40 ms
      pressed = down;
      lastSame = now;
      if (pressed) { since = now; held = false; }
      else if (!held) return TAP;
    }
    if (pressed && !held && now - since >= 800) { held = true; return HOLD; }
    return NO_TOUCH;
  }
};

// Adds one screen row of text to cover[] (0-255), drawn at 1x or smoothly enlarged
static void coverRow(const Font &f, int scale, int x, int baseline, const char *s, int y, uint8_t *cover) {
  for (; *s; s++) {
    uint8_t c = (uint8_t)*s;
    if (c < f.first || c > f.last) continue;
    const Glyph &g = f.glyphs[c - f.first];
    const uint8_t *bits = f.data + g.offset;
    int stride = (g.w + 1) / 2;
    auto at = [&](int col, int row) -> int {
      if (col < 0 || row < 0 || col >= g.w || row >= g.h) return 0;
      uint8_t b = bits[row * stride + col / 2];
      return ((col & 1) ? (b & 15) : (b >> 4)) * 17;
    };
    int py = y - baseline - g.yo * scale;
    if (py >= -scale && py < (g.h + 1) * scale) {
      float v = (py + 0.5f) / scale - 0.5f;
      int row = (int)floorf(v);
      float fy = v - row;
      for (int px = -scale; px < (g.w + 1) * scale; px++) {
        int sx = x + g.xo * scale + px;
        if (sx < 0 || sx >= SCREEN_W) continue;
        float u = (px + 0.5f) / scale - 0.5f;
        int col = (int)floorf(u);
        float fx = u - col;
        float a = (at(col, row) * (1 - fx) + at(col + 1, row) * fx) * (1 - fy)
                + (at(col, row + 1) * (1 - fx) + at(col + 1, row + 1) * fx) * fy;
        if (scale > 1) {                     // sharpen the edge that enlarging softens
          a = (a - 128) * 1.7f + 128;
          a = a < 0 ? 0 : a > 255 ? 255 : a;
        }
        if (a > cover[sx]) cover[sx] = (uint8_t)a;
      }
    }
    x += g.adv * scale;
  }
}

// Night mode: black screen, red digits, which disturb night vision the least
static void nightRow(int y, uint16_t *out, const char *time, const char *info) {
  uint8_t cover[SCREEN_W] = {0};
  bool small = y > 210;
  if (small) coverRow(FontSmall, 1, (SCREEN_W - textWidth(FontSmall, info)) / 2, 246, info, y, cover);
  else coverRow(FontBig, 2, (SCREEN_W - 2 * textWidth(FontBig, time)) / 2, 188, time, y, cover);
  int r = small ? 190 : 235, g = small ? 52 : 58, b = small ? 24 : 22;
  for (int x = 0; x < SCREEN_W; x++) {
    int a = cover[x];
    out[x] = swap16(((r * a / 255 >> 3) << 11) | ((g * a / 255 >> 2) << 5) | (b * a / 255 >> 3));
  }
}
