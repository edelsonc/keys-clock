// Florida Keys desk clock for the 4.0" ESP32 "Cheap Yellow Display" (ST7796, 480x320)
//
// Core 0: downloads video frames from keys_stream.py, and the weather
// Core 1: decodes frames, blends the clock on top, draws to the screen
//
// Libraries (Library Manager): LovyanGFX, JPEGDEC, ArduinoJson (v7)
// Board: "ESP32 Dev Module"

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include <LovyanGFX.hpp>
#include <JPEGDEC.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#if !__has_include("config.h")
#error "Copy config.example.h to config.h and fill in your settings"
#endif
#include "config.h"
#include "overlay.h"
#include "scene.h"
#include "controls.h"

// Tap: next view (each cam in the relay's cams.txt, then the sky).  Hold: night mode.
// Optional settings. To change one, add its #define line to config.h.
#ifndef NIGHT_MODE_BRIGHT
#define NIGHT_MODE_BRIGHT 15               // backlight in night mode, 1-255
#endif
#ifndef NIGHT_AUTO
#define NIGHT_AUTO 0                       // 1 = night mode turns itself on at NIGHT_START
#endif
#ifndef WARMTH
#define WARMTH 15                          // 0-50, takes blue out of a screen that looks too cold
#endif
#ifndef PIN_TOUCH_IRQ
#define PIN_TOUCH_IRQ 36                   // low while the screen is pressed
#endif

// ───────────── Display ─────────────
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 panel;
  lgfx::Bus_SPI bus;
  lgfx::Light_PWM light;
 public:
  LGFX() {
    auto b = bus.config();
    b.spi_host = SPI2_HOST;
    b.spi_mode = 0;
    b.freq_write = LCD_SPI_HZ;
    b.freq_read = 16000000;
    b.spi_3wire = false;
    b.use_lock = true;
    b.dma_channel = SPI_DMA_CH_AUTO;
    b.pin_sclk = PIN_SCLK;
    b.pin_mosi = PIN_MOSI;
    b.pin_miso = PIN_MISO;
    b.pin_dc = PIN_DC;
    bus.config(b);
    panel.setBus(&bus);

    auto p = panel.config();
    p.pin_cs = PIN_CS;
    p.pin_rst = -1;               // tied to the ESP32's own reset
    p.pin_busy = -1;
    p.panel_width = 320;
    p.panel_height = 480;
    p.invert = LCD_INVERT;
    p.rgb_order = LCD_RGB;
    p.readable = false;
    p.bus_shared = false;
    panel.config(p);

    auto l = light.config();
    l.pin_bl = PIN_BL;
    l.invert = false;
    l.freq = 12000;
    l.pwm_channel = 7;
    light.config(l);
    panel.setLight(&light);
    setPanel(&panel);
  }
};

LGFX lcd;
JPEGDEC *jpeg;

// ───────────── Shared between cores ─────────────
struct Frame { uint8_t *data; int len; int cam; };
const int MAX_CAMS = 6;
struct CamList { int count; char name[MAX_CAMS][24]; };
const int FRAME_MAX = 40 * 1024;           // biggest JPEG accepted
const uint32_t VIDEO_TIMEOUT_MS = 15000;   // then show the painted sky instead

QueueHandle_t emptyFrames, readyFrames, weatherBox, camBox, touchEvents;
volatile int wantCam = 0;                  // which cam to ask the relay for
volatile bool wantVideo = false;           // the network task rests when the cam isn't on screen
volatile int weatherError = 0;             // shown on screen if the weather can't load
Weather weather = {};                      // core 1's copy
volatile uint32_t lastReply = 0;           // last time anything answered over the network
volatile uint32_t netBeat = 0;             // last sign of life from the network task

// ───────────── Core 0: network ─────────────
bool fetchFrame(HTTPClient &http, WiFiClient &client, Frame &f) {
  bool ok = false;
  http.setReuse(true);                     // one connection for every frame
  http.setConnectTimeout(3000);
  http.setTimeout(5000);
  f.cam = wantCam;
  if (!http.begin(client, String(FRAME_URL) + "?cam=" + String(f.cam))) return false;
  int code = http.GET();
  if (code > 0) lastReply = millis();
  int len = http.getSize();
  if (code == 200 && len > 0 && len <= FRAME_MAX) {
    int got = 0;
    uint32_t last = millis();
    while (got < len && millis() - last < 3000) {
      int n = client.available();
      if (n > 0) {
        n = client.read(f.data + got, min(n, len - got));
        if (n > 0) { got += n; last = millis(); }
      } else if (!client.connected()) {
        break;
      } else {
        vTaskDelay(1);
      }
    }
    ok = (got == len);
    f.len = len;
  } else {
    Serial.printf("frame: http %d, %d bytes\n", code, len);
  }
  http.end();
  if (!ok) client.stop();
  return ok;
}

// Asks the relay which cams it has, one name per line
bool fetchCams(HTTPClient &http, WiFiClient &client) {
  String url = FRAME_URL;
  url.replace("/frame.jpg", "/cams");
  http.setReuse(true);
  http.setConnectTimeout(3000);
  http.setTimeout(5000);
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  CamList list = {};
  if (code == 200) {
    String text = http.getString();
    int pos = 0;
    for (const char *p = text.c_str(); *p && list.count < MAX_CAMS; p++) {
      if (*p != '\n') {
        if (pos < 23) list.name[list.count][pos++] = *p;
      }
      if (*p == '\n' || !p[1]) {
        if (pos) list.count++;
        pos = 0;
      }
    }
  }
  http.end();
  if (!list.count) { client.stop(); return false; }
  xQueueOverwrite(camBox, &list);
  return true;
}

bool fetchWeather(Weather &w, bool secure) {
  String url = secure ? "https" : "http";
  url += "://api.open-meteo.com/v1/forecast?latitude=" LATITUDE "&longitude=" LONGITUDE
         "&current=temperature_2m,weather_code,wind_speed_10m,is_day"
         "&daily=temperature_2m_max,temperature_2m_min&forecast_days=1&timezone=auto";
  if (!USE_METRIC) url += "&temperature_unit=fahrenheit&wind_speed_unit=mph";

  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure tls;
  if (secure) tls.setInsecure();           // public data, nothing secret is sent
  http.setConnectTimeout(8000);
  http.setTimeout(8000);
  if (!http.begin(secure ? (WiFiClient &)tls : plain, url)) return false;
  int code = http.GET();
  bool ok = false;
  if (code == 200) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, http.getString());
    if (!err && doc["current"]["temperature_2m"].is<float>()) {
      JsonObject c = doc["current"];
      w.temp = lroundf(c["temperature_2m"].as<float>());
      w.wind = lroundf(c["wind_speed_10m"].as<float>());
      w.high = lroundf(doc["daily"]["temperature_2m_max"][0].as<float>());
      w.low  = lroundf(doc["daily"]["temperature_2m_min"][0].as<float>());
      w.code = c["weather_code"].as<int>();
      strlcpy(w.desc, weatherText(w.code, c["is_day"].as<int>() == 1), sizeof w.desc);
      w.valid = ok = true;
    } else {
      Serial.printf("weather: bad reply (%s)\n", err.c_str());
    }
  }
  http.end();
  if (code > 0) lastReply = millis();
  weatherError = ok ? 0 : code;
  Serial.printf("weather over %s: http %d, %s, free heap %u, largest block %u\n", secure ? "https" : "http", code,
                ok ? "ok" : "failed", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  return ok;
}

void networkTask(void *) {
  WiFiClient client;
  HTTPClient *http = new HTTPClient();
  uint32_t weatherAt = millis(), rejoinAt = millis(), probeAt = millis(), videoAt = millis(), camsAt = millis();
  for (;;) {
    netBeat = millis();

    // Quiet for a while: see whether the weather service still answers
    uint32_t quiet = wantVideo ? 120000 : 300000;
    bool rejoin = false;
    if (millis() - lastReply > quiet && millis() - probeAt > quiet) {
      Weather w = {};
      rejoin = WiFi.status() != WL_CONNECTED || !fetchWeather(w, false);
      if (w.valid) xQueueOverwrite(weatherBox, &w);
      probeAt = millis();
    }
    // Only the video is stuck. Rejoin now and then in case it's us and not the relay
    if (!wantVideo) videoAt = millis();
    if (millis() - videoAt > 300000 && millis() - rejoinAt > 600000) rejoin = true;
    if (rejoin) {
      rejoinAt = millis();
      Serial.println("network: no replies, rejoining Wi-Fi");
      client.stop();
      WiFi.disconnect();
      vTaskDelay(pdMS_TO_TICKS(500));
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    if (WiFi.status() != WL_CONNECTED) { vTaskDelay(pdMS_TO_TICKS(250)); continue; }

    if ((int32_t)(millis() - weatherAt) >= 0) {
      Weather w = {};
      // Plain http first: encryption needs a big chunk of memory the video buffers may be using
      bool ok = fetchWeather(w, false) || fetchWeather(w, true);
      if (ok) xQueueOverwrite(weatherBox, &w);
      weatherAt = millis() + (ok ? 15 : 1) * 60000UL;
    }

    if (!wantVideo) {
      client.stop();
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    if ((int32_t)(millis() - camsAt) >= 0) camsAt = millis() + (fetchCams(*http, client) ? 600000 : 30000);

    Frame f;
    if (xQueueReceive(emptyFrames, &f, pdMS_TO_TICKS(500)) != pdTRUE) continue;
    if (fetchFrame(*http, client, f)) {
      videoAt = millis();
      xQueueSend(readyFrames, &f, portMAX_DELAY);
    } else {
      xQueueSend(emptyFrames, &f, portMAX_DELAY);
      delete http;                         // start clean in case the connection is confused
      http = new HTTPClient();
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }
}

void touchTask(void *) {
  TouchReader reader;
  for (;;) {
    Gesture g = reader.update(digitalRead(PIN_TOUCH_IRQ) == LOW, millis());
    if (g != NO_TOUCH) xQueueSend(touchEvents, &g, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// Last resort: restart if the network task has hung, or nothing has answered for 10 minutes.
// The time and the chosen mode both survive this.
void checkNetwork() {
  uint32_t now = millis();
  bool hung = now - netBeat > 180000 && (int32_t)(now - netBeat) > 0;
  bool silent = now - lastReply > 600000 && (int32_t)(now - lastReply) > 0;
  if (hung || silent) {
    Serial.printf("restarting: %s\n", hung ? "network task stuck" : "no replies for 10 minutes");
    delay(100);
    ESP.restart();
  }
}

// ───────────── Core 1: drawing ─────────────
// Colour correction for the panel, one table per colour
uint16_t redMap[32], greenMap[64], blueMap[32];

void buildColors() {
  for (int i = 0; i < 64; i++) {
    greenMap[i] = (i * (1000 - WARMTH * 3) + 500) / 1000 << 5;
    if (i < 32) {
      redMap[i] = i << 11;
      blueMap[i] = (i * (100 - WARMTH) + 50) / 100;
    }
  }
}

void correctColors(uint16_t *px, int n) {
  while (n--) {
    uint16_t v = swap16(*px);
    *px++ = swap16(redMap[v >> 11] | greenMap[(v >> 5) & 63] | blueMap[v & 31]);
  }
}

Preferences prefs;
const int SKY = -1;
int view = 0;                              // a cam number, or SKY. Remembered through power cuts
bool nightMode = false;                    // so is this
CamList cams = {1, {"cam"}};               // until the relay tells us more
int clockMinute = -1;                      // minutes since midnight, -1 until the clock is set
char timeText[8] = "--:--", dateText[24] = "Setting clock";

int drawBlock(JPEGDRAW *d) {
  correctColors(d->pPixels, d->iWidth * d->iHeight);
  blendOverlay(d->pPixels, d->x, d->y, d->iWidth, d->iHeight);
  lcd.pushImageDMA(d->x, d->y, d->iWidth, d->iHeight, (lgfx::swap565_t *)d->pPixels);
  return 1;
}

bool showFrame(Frame &f) {
  if (!jpeg->openRAM(f.data, f.len, drawBlock)) return false;
  jpeg->setPixelType(RGB565_BIG_ENDIAN);
  lcd.startWrite();
  bool ok = jpeg->decode(0, 0, JPEG_USES_DMA);
  lcd.waitDMA();
  lcd.endWrite();
  jpeg->close();
  return ok;
}

// Draws the sky or the night clock. Stops early if the screen is touched.
void drawStill(const char *note) {
  static uint16_t line[SCREEN_W];
  float (*rgb)[3] = nightMode ? nullptr : (float (*)[3])malloc(SCREEN_W * sizeof *rgb);
  time_t now = time(nullptr);
  bool sky = rgb && now > 1700000000;      // the sky needs the real time
  if (sky) {
    updateScene(now, atof(LATITUDE), atof(LONGITUDE), weather, USE_24_HOUR);
    if (note) {
      strlcpy(scene.sunText, note, sizeof scene.sunText);
      scene.moonText[0] = 0;
    }
  }
  char info[64];
  if (weather.valid) snprintf(info, sizeof info, "%s    %d%c  %s", dateText, weather.temp, DEGREE, weather.desc);
  else strlcpy(info, dateText, sizeof info);

  lcd.startWrite();
  for (int y = 0; y < SCREEN_H && !uxQueueMessagesWaiting(touchEvents); y++) {
    if (nightMode) {
      nightRow(y, line, timeText, info);
    } else {
      if (sky) sceneRow(y, line, rgb);
      else for (int x = 0; x < SCREEN_W; x++) line[x] = fallbackColor(y);
      correctColors(line, SCREEN_W);
      blendOverlay(line, 0, y, SCREEN_W, 1);
    }
    lcd.pushImage(0, y, SCREEN_W, 1, (lgfx::swap565_t *)line);
  }
  lcd.endWrite();
  free(rgb);
}

void applyMode() {
  if (view != SKY) wantCam = view;
  wantVideo = view != SKY && !nightMode;
  int hour = clockMinute / 60;
  bool late = clockMinute >= 0 && (hour >= NIGHT_START || hour < NIGHT_END);
  lcd.setBrightness(nightMode ? NIGHT_MODE_BRIGHT : late ? BRIGHT_NIGHT : BRIGHT_DAY);
}

void saveMode() {
  prefs.putInt("view", view);
  prefs.putBool("night", nightMode);
}

// Returns true if something changed. In night mode, any touch wakes the clock.
bool handleTouch() {
  Gesture g;
  if (xQueueReceive(touchEvents, &g, 0) != pdTRUE) return false;
  if (nightMode) nightMode = false;
  else if (g == HOLD) nightMode = true;
  else view = view + 1 < cams.count ? view + 1 : SKY;
  Serial.printf("touch: %s, now showing %s\n", g == HOLD ? "hold" : "tap", nightMode ? "night" : view == SKY ? "sky" : view < cams.count ? cams.name[view] : "cam");
  applyMode();
  saveMode();
  return true;
}

// Rebuilds the text layer when the minute or the weather changes
bool updateOverlay() {
  static int lastMinute = -1;
  bool newWeather = xQueueReceive(weatherBox, &weather, 0) == pdTRUE;

  struct tm t;
  bool haveTime = getLocalTime(&t, 0);
  int minute = haveTime ? t.tm_hour * 60 + t.tm_min : -2;
  if (minute == lastMinute && !newWeather) return false;
  bool newMinute = minute != lastMinute;
  lastMinute = minute;

  char ampm[4] = "";
  if (haveTime) {
    int h = t.tm_hour;
    if (!USE_24_HOUR) {
      strcpy(ampm, h < 12 ? "AM" : "PM");
      h = h % 12 ? h % 12 : 12;
    }
    snprintf(timeText, sizeof timeText, USE_24_HOUR ? "%02d:%02d" : "%d:%02d", h, t.tm_min);
    char wd[12];
    strftime(wd, sizeof wd, "%a, %b", &t);
    snprintf(dateText, sizeof dateText, "%s %d", wd, t.tm_mday);
    clockMinute = minute;
    bool was = nightMode;
    if (newMinute && minute == NIGHT_END * 60) nightMode = false;          // back to normal each morning
    if (newMinute && NIGHT_AUTO && minute == NIGHT_START * 60) nightMode = true;
    if (was != nightMode) saveMode();
    applyMode();
  }
  char problem[24] = "Weather loading";
  if (weatherError) snprintf(problem, sizeof problem, "Weather error %d", weatherError);
  renderOverlay(timeText, ampm, dateText, PLACE_NAME, weather, problem);
  return true;
}

// One throwaway reading, sent by hand, leaves the touch chip signalling presses on its IRQ pin
void armTouch() {
  for (int pin : {PIN_CS, PIN_SCLK, PIN_MOSI}) pinMode(pin, OUTPUT);
  digitalWrite(PIN_CS, HIGH);              // keep the display out of it
  digitalWrite(PIN_SCLK, LOW);
  digitalWrite(PIN_TOUCH_CS, LOW);
  for (int i = 0; i < 24; i++) {
    digitalWrite(PIN_MOSI, i < 8 && (0x90 >> (7 - i) & 1) ? HIGH : LOW);
    delayMicroseconds(2);
    digitalWrite(PIN_SCLK, HIGH);
    delayMicroseconds(2);
    digitalWrite(PIN_SCLK, LOW);
  }
  digitalWrite(PIN_TOUCH_CS, HIGH);
}

void setup() {
  Serial.begin(115200);
  for (int pin : {PIN_TOUCH_CS, PIN_AMP_EN, PIN_LED_R, PIN_LED_G, PIN_LED_B}) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, HIGH);               // touch deselected, amp and LED off
  }

  pinMode(PIN_TOUCH_IRQ, INPUT);
  armTouch();

  lcd.init();
  lcd.setRotation(LCD_ROTATION);
  lcd.setBrightness(BRIGHT_DAY);

  // Claim the big buffers before Wi-Fi breaks up the heap
  emptyFrames = xQueueCreate(2, sizeof(Frame));
  readyFrames = xQueueCreate(2, sizeof(Frame));
  weatherBox  = xQueueCreate(1, sizeof(Weather));
  camBox      = xQueueCreate(1, sizeof(CamList));
  touchEvents = xQueueCreate(4, sizeof(Gesture));
  bool memoryOk = true;
  for (int i = 0; i < 2; i++) {
    Frame f = {(uint8_t *)malloc(FRAME_MAX), 0};
    memoryOk = memoryOk && f.data;
    xQueueSend(emptyFrames, &f, 0);
  }
  ovText = (uint8_t *)calloc(SCREEN_W / 2, OV_H);
  // The decoder holds the pixels being sent, so it must be in DMA-capable memory
  void *mem = heap_caps_malloc(sizeof(JPEGDEC), MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  if (!memoryOk || !ovText || !mem) {
    Serial.println("Out of memory");
    lcd.drawString("Out of memory", 10, 10);
    for (;;) delay(1000);
  }
  jpeg = new (mem) JPEGDEC();

  prefs.begin("keysclock");
  view = constrain((int)prefs.getInt("view", 0), SKY, MAX_CAMS - 1);
  nightMode = prefs.getBool("night", false);
  applyMode();
  buildColors();
  setenv("TZ", TIMEZONE, 1);               // after a restart the clock is already set
  tzset();
  updateOverlay();
  drawStill(nullptr);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);                    // power saving stalls the video
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  configTzTime(TIMEZONE, "pool.ntp.org", "time.nist.gov");

  xTaskCreatePinnedToCore(networkTask, "network", 10240, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(touchTask, "touch", 3072, nullptr, 2, nullptr, 0);
}

void loop() {
  checkNetwork();
  static uint32_t lastVideo = 0, statsAt = 0;
  static int frames = 0;
  static bool live = false, connecting = true;
  static uint32_t connectStart = 0;

  bool changed = updateOverlay();
  bool switched = handleTouch();
  if (xQueueReceive(camBox, &cams, 0) == pdTRUE && view >= cams.count) {   // that cam was removed
    view = 0;
    applyMode();
    saveMode();
    switched = true;
  }
  if (switched) {
    changed = true;
    live = false;
    connecting = wantVideo;
    connectStart = millis();
  }
  if (!wantVideo) live = connecting = false;

  Frame f;
  if (xQueueReceive(readyFrames, &f, pdMS_TO_TICKS(100)) == pdTRUE) {
    if (!wantVideo || f.cam != view) {
      // left over from before the switch, so skip it
    } else if (showFrame(f)) {
      live = true;
      connecting = false;
      lastVideo = millis();
      frames++;
    } else {
      Serial.printf("jpeg error %d\n", jpeg->getLastError());
    }
    xQueueSend(emptyFrames, &f, portMAX_DELAY);
  }

  if (live && millis() - lastVideo > VIDEO_TIMEOUT_MS) {
    live = false;
    changed = true;
  }
  if (connecting && millis() - connectStart > 60000) {   // no answer: go back to a plain sky
    connecting = false;
    changed = true;
  }
  if (!live && changed) {
    char note[48];
    snprintf(note, sizeof note, "Connecting to %s", view >= 0 && view < cams.count ? cams.name[view] : "cam");
    drawStill(connecting ? note : nullptr);
  }

  if (millis() - statsAt >= 10000) {
    Serial.printf("%.1f fps, wifi %d dBm, ip %s, free heap %u\n", frames * 1000.0 / (millis() - statsAt),
                  (int)WiFi.RSSI(), WiFi.localIP().toString().c_str(), (unsigned)ESP.getFreeHeap());
    statsAt = millis();
    frames = 0;
  }
}
