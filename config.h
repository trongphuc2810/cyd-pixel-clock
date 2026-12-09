#pragma once

// ============================================================================
// CYD Hardware Pin Configuration (ESP32-2432S028R)
// ============================================================================
#define TFT_BL          21
#define BOOT_BTN        0
#define LDR_PIN         34      // Ambient light sensor (ADC1_CH6)

// Auto-Brightness limits
#define BRIGHT_MIN_PCT  3       // Minimum 3% in dark
#define BRIGHT_MAX_PCT  25      // Max 25% — dim desk companion, never blinding
#define LDR_BRIGHT_ADC  500     // ADC value when ambient is bright/comfortable
#define LDR_DARK_ADC    1600    // ADC value in a dark room (calibrated on this CYD:
                                //   lights on ~7, lights off ~880)
#define LDR_CURVE_GAMMA 0.65f   // <1 = concave: dim quickly, then flatten
#define LDR_DEADBAND    120     // ignore ADC drift smaller than this (anti-flicker)

// Touch Controller (XPT2046 over HSPI)
#define TOUCH_CS        33
#define TOUCH_IRQ       36
#define TOUCH_MOSI      32
#define TOUCH_MISO      39
#define TOUCH_CLK       25

// Touch Coordinate Calibration for 320x240 (Rotation 1)
#define TS_MINX         200
#define TS_MAXX         3700
#define TS_MINY         240
#define TS_MAXY         3800

// ============================================================================
// Firmware & OTA Configuration
// ============================================================================
#define FIRMWARE_VERSION "v1.1.14-companion"
#define GITHUB_REPO      "trongphuc2810/cyd-pixel-clock"

// LISTEN watchdog: LISTENING is a Hermes-driven pose and the idle ladder skips
// it, so a dropped "IDLE" (agent restart, crashed hook, lost POST) used to
// freeze the pet on that pose until a manual reboot. Fall back after 2 minutes
// with no new /api/muse command (or at once when the host link drops).
#define LISTEN_TIMEOUT_MS 120000UL
// THINKING/SPEAKING/LAPTOP can legitimately run longer (long tool calls), so
// give them 5 minutes before the same safety net drops them back to IDLE.
#define AGENT_MODE_TIMEOUT_MS 300000UL

// ============================================================================
// WiFi & Captive Portal Configuration (Zero hardcoded secrets)
// ============================================================================
#define AP_SSID          "CYD-Clock-Setup"
#define AP_PASS          "" // Open captive portal for easy phone setup

// NTP Servers & Timezone (UTC+7 for Vietnam)
#define NTP_SERVER_1     "pool.ntp.org"
#define NTP_SERVER_2     "time.google.com"
#define GMT_OFFSET_SEC   (7 * 3600)
#define DAYLIGHT_OFFSET  0

// ============================================================================
// Color Palette (Pure Black & Crisp White Minimalist Retro)
// ============================================================================
#define COLOR_BG         0x0000 // Pure Black #000000
#define COLOR_WHITE      0xFFFF // Crisp White #FFFFFF
#define COLOR_GRAY_DARK  0x2104 // ~#222222
#define COLOR_GRAY_MID   0x8410 // ~#888888
#define COLOR_GRAY_LIGHT 0xC618 // ~#CCCCCC
#define COLOR_DIVIDER    0x2965 // ~#2A2A2A
#define COLOR_RED        0xF800 // Crisp Vivid Red #FF0000 (Sports Accent)
#define COLOR_GREEN      0x076E // Vivid Emerald Green #00E676 (Status Online)
#define COLOR_GOLD_BASE  0xD502 // Rich Warm Deep Gold #DAA014
#define COLOR_GOLD_WARM  0xFE03 // Bright Sunny Gold #FFC31E
#define COLOR_GOLD_SHINE 0xFF4E // Luminous Gold Sheen #FFE778
#define COLOR_GOLD_PEAK  0xFFFF // Specular Pure Shine #FFFFFF
