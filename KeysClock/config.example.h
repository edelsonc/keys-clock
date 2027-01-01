#pragma once
// Copy this file to config.h and fill it in. Git ignores config.h, so your
// Wi-Fi password stays off GitHub.
// ───────────── Edit these ─────────────
#define WIFI_SSID    "your-wifi"          // 2.4 GHz network (the ESP32 has no 5 GHz)
#define WIFI_PASS    "your-password"

// Address of the Renegade running keys_stream.py (setup-renegade.sh prints it)
#define FRAME_URL    "http://192.168.1.50:8090/frame.jpg"

// Weather location. Change all three to your own.
#define PLACE_NAME   "Marathon"
#define LATITUDE     "24.71"
#define LONGITUDE    "-81.10"

// US Eastern with automatic daylight saving. Central would be "CST6CDT,M3.2.0,M11.1.0"
#define TIMEZONE     "EST5EDT,M3.2.0,M11.1.0"
#define USE_24_HOUR  0
#define USE_METRIC   0

// Backlight: 0-255, dimmed overnight
#define BRIGHT_DAY   220
#define BRIGHT_NIGHT 30
#define NIGHT_START  22                   // 10 pm
#define NIGHT_END    7                    //  7 am

// Night mode (hold the screen)
#define NIGHT_MODE_BRIGHT 15              // 1-255
#define NIGHT_AUTO   0                    // 1 = comes on by itself at NIGHT_START

// ───────────── Screen fixes ─────────────
#define WARMTH       15                   // 0-50: raise it if the screen looks too blue
#define LCD_ROTATION 1                    // 3 = upside down
#define LCD_INVERT   false                // true if the picture looks like a negative
#define LCD_RGB      false                // true if red and blue are swapped
#define LCD_SPI_HZ   40000000             // try 80000000 for more fps; go back if you see glitches

// ───────────── 4.0" ESP32-32E (E32R40T) pins ─────────────
#define PIN_SCLK 14
#define PIN_MOSI 13
#define PIN_MISO 12
#define PIN_CS   15
#define PIN_DC    2
#define PIN_BL   27
#define PIN_TOUCH_CS 33
#define PIN_AMP_EN    4                   // speaker amp, active low
#define PIN_LED_R    22                   // RGB LED, active low
#define PIN_LED_G    16
#define PIN_LED_B    17
