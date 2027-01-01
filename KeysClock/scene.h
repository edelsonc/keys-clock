#pragma once
// The sky shown when there is no video: sun, moon (real position and phase),
// stars, clouds and rain, worked out from the clock, your location and the weather.
#include <math.h>
#include <initializer_list>
#include <time.h>
#include "overlay.h"

// ───────────── Astronomy (low precision, good to about a degree) ─────────────
static const double RAD = M_PI / 180, OBLIQ = 23.4397 * M_PI / 180;
struct SkyPos { double alt, az, ra, dec, parallactic, dist; };   // radians; az from north, clockwise

static double daysSince2000(time_t t) { return (double)t / 86400.0 - 10957.5; }

static SkyPos fromEcliptic(double d, double lon, double lat, double dist, double phi, double west) {
  SkyPos p;
  p.dist = dist;
  p.ra  = atan2(sin(lon) * cos(OBLIQ) - tan(lat) * sin(OBLIQ), cos(lon));
  p.dec = asin(sin(lat) * cos(OBLIQ) + cos(lat) * sin(OBLIQ) * sin(lon));
  double H = fmod(RAD * (280.16 + 360.9856235 * d) - west - p.ra, 2 * M_PI);
  p.alt = asin(sin(phi) * sin(p.dec) + cos(phi) * cos(p.dec) * cos(H));
  p.az  = M_PI + atan2(sin(H), cos(H) * sin(phi) - tan(p.dec) * cos(phi));
  p.parallactic = atan2(sin(H), tan(phi) * cos(p.dec) - sin(p.dec) * cos(H));
  return p;
}
static SkyPos sunAt(time_t t, double latDeg, double lonDeg) {
  double d = daysSince2000(t), M = RAD * (357.5291 + 0.98560028 * d);
  double C = RAD * (1.9148 * sin(M) + 0.02 * sin(2 * M) + 0.0003 * sin(3 * M));
  return fromEcliptic(d, M + C + RAD * 102.9372 + M_PI, 0, 149598000, RAD * latDeg, -RAD * lonDeg);
}
static SkyPos moonAt(time_t t, double latDeg, double lonDeg) {
  double d = daysSince2000(t);
  double L = RAD * (218.316 + 13.176396 * d), M = RAD * (134.963 + 13.064993 * d), F = RAD * (93.272 + 13.229350 * d);
  double D = RAD * (297.850 + 12.190749 * d), Ms = RAD * (357.5291 + 0.98560028 * d);
  double lon = L + RAD * (6.289 * sin(M) + 1.274 * sin(2 * D - M) + 0.658 * sin(2 * D) - 0.186 * sin(Ms));
  double lat = RAD * (5.128 * sin(F) + 0.281 * sin(M + F));
  SkyPos p = fromEcliptic(d, lon, lat, 385001 - 20905 * cos(M), RAD * latDeg, -RAD * lonDeg);
  p.alt -= asin(6378.0 / p.dist) * cos(p.alt);          // we stand on the surface, not at the centre
  return p;
}
struct MoonPhase { float lit; float tilt; bool waxing; double elongation; };
static MoonPhase phaseOf(const SkyPos &s, const SkyPos &m) {
  double phi = acos(sin(s.dec) * sin(m.dec) + cos(s.dec) * cos(m.dec) * cos(s.ra - m.ra));
  double inc = atan2(s.dist * sin(phi), m.dist - s.dist * cos(phi));
  double ang = atan2(cos(s.dec) * sin(s.ra - m.ra),
                     sin(s.dec) * cos(m.dec) - cos(s.dec) * sin(m.dec) * cos(s.ra - m.ra));
  return {(float)((1 + cos(inc)) / 2), (float)(ang - m.parallactic), ang < 0, phi};
}
static const char *phaseName(const MoonPhase &p) {
  double e = p.elongation / RAD;                        // 0 = new, 180 = full
  if (e < 9) return "New moon";
  if (e > 170) return "Full moon";
  if (e < 84) return p.waxing ? "Waxing crescent" : "Waning crescent";
  if (e <= 96) return p.waxing ? "First quarter" : "Last quarter";
  return p.waxing ? "Waxing gibbous" : "Waning gibbous";
}
// Next time the sun or moon crosses the horizon within a day; 0 if it doesn't
static time_t nextCrossing(SkyPos (*body)(time_t, double, double), time_t t, double lat, double lon, double h0, bool &rising) {
  bool up = body(t, lat, lon).alt > h0;
  for (time_t a = t; a < t + 90000; a += 600) {
    if ((body(a + 600, lat, lon).alt > h0) == up) continue;
    time_t lo = a, hi = a + 600;
    while (hi - lo > 20) { time_t mid = lo + (hi - lo) / 2; if ((body(mid, lat, lon).alt > h0) == up) lo = mid; else hi = mid; }
    rising = !up;
    return hi;
  }
  return 0;
}

// ───────────── Scene ─────────────
struct Scene {
  bool  ready;
  float sunAlt, sunX, sunY, moonX, moonY;
  bool  moonUp;
  MoonPhase phase;
  float top[3], hor[3];
  float cloud, gloom, stars;
  bool  rain, snow;
  char  sunText[48], moonText[48];
};
static Scene scene;
static const int HORIZON = 206;
static const float MOON_R = 21;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float ramp(float a, float b, float v) { v = clampf((v - a) / (b - a), 0, 1); return v * v * (3 - 2 * v); }
static uint32_t hash2(int x, int y) {
  uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
  h = (h ^ (h >> 13)) * 1274126177u;
  return h ^ (h >> 16);
}
static float noise2(float x, float y) {
  int ix = (int)floorf(x), iy = (int)floorf(y);
  float fx = x - ix, fy = y - iy;
  fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
  float a = hash2(ix, iy) & 1023, b = hash2(ix + 1, iy) & 1023, c = hash2(ix, iy + 1) & 1023, d = hash2(ix + 1, iy + 1) & 1023;
  return ((a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy) / 1023;
}

static void clockText(char *out, size_t n, time_t t, bool h24) {
  struct tm tmv;
  localtime_r(&t, &tmv);
  if (h24) snprintf(out, n, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  else snprintf(out, n, "%d:%02d %s", tmv.tm_hour % 12 ? tmv.tm_hour % 12 : 12, tmv.tm_min, tmv.tm_hour < 12 ? "AM" : "PM");
}
// The view faces the equator: rising side at one edge, setting side at the other.
static void toScreen(const SkyPos &p, double lat, float &x, float &y) {
  double az = fmod(p.az / RAD + 720, 360);
  double off = lat >= 0 ? az - 180 : (az > 180 ? 360 - az : -az);
  x = SCREEN_W / 2 + off / 125 * (SCREEN_W / 2);
  y = HORIZON - p.alt / RAD / 78 * 152;
}

static void updateScene(time_t now, double lat, double lon, const Weather &w, bool h24) {
  Scene &s = scene;
  SkyPos sun = sunAt(now, lat, lon), moon = moonAt(now, lat, lon);
  s.sunAlt = sun.alt / RAD;
  toScreen(sun, lat, s.sunX, s.sunY);
  toScreen(moon, lat, s.moonX, s.moonY);
  s.moonUp = moon.alt > -1.5 * RAD;
  s.phase = phaseOf(sun, moon);

  int c = w.valid ? w.code : 0;
  s.cloud = c == 1 ? 0.22f : c == 2 ? 0.48f : c >= 3 ? 0.95f : 0;
  s.snow = (c >= 71 && c <= 77) || c == 85 || c == 86;
  s.rain = c >= 51 && !s.snow;
  s.gloom = s.rain ? 0.75f : c >= 3 ? 0.55f : 0;

  static const float key[][7] = {   // sun altitude, top of sky, horizon
    {-16,   3,   6,  20,  12,  22,  46}, {-9,  10,  18,  50,  44,  48,  92},
    { -4,  30,  46, 100, 196, 112,  92}, { 0,  58,  90, 156, 252, 160,  88},
    {  7,  70, 134, 210, 236, 204, 160}, {16,  44, 116, 208, 166, 208, 238}};
  int i = 0;
  while (i < 4 && s.sunAlt > key[i + 1][0]) i++;
  float t = clampf((s.sunAlt - key[i][0]) / (key[i + 1][0] - key[i][0]), 0, 1);
  for (int k = 0; k < 3; k++) {
    s.top[k] = key[i][1 + k] + (key[i + 1][1 + k] - key[i][1 + k]) * t;
    s.hor[k] = key[i][4 + k] + (key[i + 1][4 + k] - key[i][4 + k]) * t;
  }
  for (float *col : {s.top, s.hor}) {                    // overcast: greyer and flatter
    float grey = (col[0] + col[1] + col[2]) / 3 * 0.8f;
    for (int k = 0; k < 3; k++) col[k] += (grey - col[k]) * s.gloom;
  }
  s.stars = ramp(-5, -12, s.sunAlt) * (1 - s.gloom);

  char tb[12];
  bool rising = false;
  time_t e = nextCrossing(sunAt, now, lat, lon, -0.833 * RAD, rising);
  s.sunText[0] = 0;
  if (e) { clockText(tb, sizeof tb, e, h24); snprintf(s.sunText, sizeof s.sunText, "%s %s", rising ? "Sunrise" : "Sunset", tb); }
  e = nextCrossing(moonAt, now, lat, lon, -0.57 * RAD, rising);
  if (e) { clockText(tb, sizeof tb, e, h24); snprintf(s.moonText, sizeof s.moonText, "%s, %s %s", phaseName(s.phase), rising ? "rises" : "sets", tb); }
  else snprintf(s.moonText, sizeof s.moonText, "%s", phaseName(s.phase));
  s.ready = true;
}

// Coverage 0..1 of the moon's disc at (dx, dy) from its centre; bright = sunlit part
static float moonDisc(float dx, float dy, float r, float &bright) {
  float d = sqrtf(dx * dx + dy * dy);
  float cover = clampf(r + 0.5f - d, 0, 1);
  if (cover <= 0) return 0;
  static float a = 99, sa = 0, ca = 1;
  if (a != scene.phase.tilt) { a = scene.phase.tilt; sa = sinf(a); ca = cosf(a); }
  float u = -dx * sa - dy * ca, v = dx * ca - dy * sa;   // u points at the sunlit edge
  float edge = (1 - 2 * scene.phase.lit) * sqrtf(fmaxf(0, r * r - v * v));
  bright = clampf((u - edge) / (r * 0.07f) + 0.5f, 0, 1);
  return cover;
}

static void textOnRow(const Font &f, int x, int baseline, const char *s, int y, float (*rgb)[3]) {
  for (; *s; s++) {
    uint8_t c = (uint8_t)*s;
    if (c < f.first || c > f.last) continue;
    const Glyph &g = f.glyphs[c - f.first];
    int row = y - baseline - g.yo;
    if (row >= 0 && row < g.h) {
      const uint8_t *bits = f.data + g.offset + row * ((g.w + 1) / 2);
      for (int col = 0; col < g.w; col++) {
        int px = x + g.xo + col;
        float a = ((col & 1) ? (bits[col / 2] & 15) : (bits[col / 2] >> 4)) / 15.0f;
        if (px >= 0 && px < SCREEN_W) for (int k = 0; k < 3; k++) rgb[px][k] += (244 - rgb[px][k]) * a;
      }
    }
    x += g.adv;
  }
}

// One screen row as big-endian RGB565. rgb is scratch space for SCREEN_W pixels.
static void sceneRow(int y, uint16_t *out, float (*rgb)[3]) {
  const Scene &s = scene;
  bool water = y >= HORIZON;
  float depth = water ? (float)(y - HORIZON) / (SCREEN_H - HORIZON) : 0;
  float f = water ? 0.80f - 0.55f * depth : (float)y / HORIZON;
  if (!water) f = f * f;
  float dayness = ramp(-6, 10, s.sunAlt);
  float glow = ramp(-12, -1, s.sunAlt) * (1 - 0.6f * ramp(4, 22, s.sunAlt)) * (1 - s.gloom);

  for (int x = 0; x < SCREEN_W; x++) {
    float *p = rgb[x];
    for (int k = 0; k < 3; k++) p[k] = s.top[k] + (s.hor[k] - s.top[k]) * f;

    if (water) {
      static const float tint[3] = {0.50f, 0.68f, 0.78f};
      for (int k = 0; k < 3; k++) p[k] *= tint[k];
      float wave = noise2(x / (14 + 50 * depth), y / (1.2f + 3 * depth)) - 0.5f;
      for (int k = 0; k < 3; k++) p[k] += wave * (6 + 26 * dayness) * (1 - 0.4f * depth);
      // Glitter path under the sun and moon
      float spread = 9 + 70 * depth, sparkle = ramp(0.45f, 0.8f, noise2(x / 5.0f + 40, y * 0.8f));
      if (s.sunAlt > -1 && s.sunAlt < 60) {
        float d = (x - s.sunX) / spread, a = expf(-d * d) * sparkle * (1 - s.gloom) * 0.8f;
        p[0] += (255 - p[0]) * a; p[1] += (222 - p[1]) * a; p[2] += (170 - p[2]) * a;
      }
      if (s.moonUp && s.sunAlt < 0) {
        float d = (x - s.moonX) / spread, a = expf(-d * d) * sparkle * (1 - s.gloom) * s.phase.lit * 0.6f;
        for (int k = 0; k < 3; k++) p[k] += (225 - p[k]) * a;
      }
    } else {
      if (s.stars > 0.02f) {                             // one star at most per 14x14 cell
        uint32_t h = hash2(x / 14, y / 14 + 500);
        if ((h & 3) == 0 && x % 14 == (int)((h >> 4) % 14) && y % 14 == (int)((h >> 9) % 14)) {
          float b = (110 + (h >> 14) % 145) * s.stars * (1 - 0.7f * f);
          for (int k = 0; k < 3; k++) p[k] += (255 - p[k]) * b / 255;
        }
      }
      float dx = x - s.sunX, dy = y - s.sunY;
      if (glow > 0.01f) {
        float a = expf(-(dx * dx + 2.2f * dy * dy) / 9000) * glow * 0.75f;
        p[0] += (255 - p[0]) * a; p[1] += (190 - p[1]) * a; p[2] += (110 - p[2]) * a * 0.8f;
      }
      if (s.sunAlt > -2) {
        float d = sqrtf(dx * dx + dy * dy), a = clampf(18.5f - d, 0, 1);
        a = fmaxf(a, d < 60 ? (1 - d / 60) * (1 - d / 60) * 0.6f : 0);
        float warm = ramp(12, 0, s.sunAlt);
        p[0] += (255 - p[0]) * a; p[1] += (246 - 50 * warm - p[1]) * a; p[2] += (214 - 110 * warm - p[2]) * a;
      }
      if (s.moonUp) {
        float mx = x - s.moonX, my = y - s.moonY, d2 = mx * mx + my * my, bright = 0;
        float night = 1 - dayness;
        if (d2 < 6400) {
          float halo = (1 - sqrtf(d2) / 80); halo *= halo * 0.35f * s.phase.lit * night;
          for (int k = 0; k < 3; k++) p[k] += (210 - p[k]) * halo;
        }
        float cover = moonDisc(mx, my, MOON_R, bright);
        if (cover > 0) {
          float seas = 1 - 0.22f * ramp(0.5f, 0.7f, noise2(mx / 9 + 7.3f, my / 9 + 3.1f));
          for (int k = 0; k < 3; k++) {
            float dark = p[k] + (30 + 6 * k - p[k]) * 0.55f * night;    // faint earthshine at night
            float lit = (k == 2 ? 226 : 242) * seas;
            p[k] += (dark + (lit - dark) * bright * (0.62f + 0.38f * night) - p[k]) * cover;
          }
        }
      }
      if (s.cloud > 0) {
        float n = 0.55f * noise2(x / 95.0f, y / 34.0f) + 0.30f * noise2(x / 40.0f + 9, y / 15.0f) + 0.15f * noise2(x / 17.0f, y / 7.0f + 5);
        float a = ramp(0.86f - 0.62f * s.cloud, 1.08f - 0.62f * s.cloud, n) * 0.88f;
        float shade = 0.72f + 0.45f * n - 0.25f * s.gloom;
        for (int k = 0; k < 3; k++) {
          float lit = (16 + 8 * k) + (232 - 16 - 8 * k) * dayness;
          lit += (s.hor[k] - lit) * glow * 0.45f;
          p[k] += (lit * shade - p[k]) * a;
        }
      }
    }
    if (s.rain) {
      int c = (x * 3 + y) / 21, r = hash2(c, 77) % 60;
      if ((x * 3 + y) % 21 < 3 && (y + r) % 60 < 16) for (int k = 0; k < 3; k++) p[k] += (190 - p[k]) * 0.28f;
    }
    if (s.snow) {
      uint32_t h = hash2(x / 11, y / 11 + 900);
      int fx = x % 11 - (int)((h >> 4) % 9), fy = y % 11 - (int)((h >> 9) % 9);
      if ((h & 1) && fx >= 0 && fx < 2 && fy >= 0 && fy < 2) for (int k = 0; k < 3; k++) p[k] += (245 - p[k]) * 0.8f;
    }
  }

  if (y < 30) {                                          // sun and moon times along the top
    float shade = 0.34f * (1 - y / 30.0f);
    for (int x = 0; x < SCREEN_W; x++) for (int k = 0; k < 3; k++) rgb[x][k] *= 1 - shade;
    textOnRow(FontSmall, 16, 21, s.sunText, y, rgb);
    int mx = SCREEN_W - 16 - textWidth(FontSmall, s.moonText);
    textOnRow(FontSmall, mx, 21, s.moonText, y, rgb);
    if (s.moonText[0]) for (int x = mx - 24; x < mx - 5; x++) {
      float bright = 0, cover = moonDisc(x - (mx - 15.0f), y - 15.0f, 7.5f, bright);
      for (int k = 0; k < 3; k++) rgb[x][k] += (70 + (240 - 70) * bright - rgb[x][k]) * cover;
    }
  }

  static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  for (int x = 0; x < SCREEN_W; x++) {                   // dither so the gradients don't band
    float d = (bayer[y & 3][x & 3] + 0.5f) / 16;
    int r = clampf(rgb[x][0] * 31 / 255 + d, 0, 31), g = clampf(rgb[x][1] * 63 / 255 + d, 0, 63), b = clampf(rgb[x][2] * 31 / 255 + d, 0, 31);
    out[x] = swap16((r << 11) | (g << 5) | b);
  }
}
