#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <SPI.h>
#include <XPT2046_Touchscreen.h>
#include <Preferences.h>
#include <time.h>

#include "config.h"
#include "muse_pixel.h"

// ── Hardware Instances ──────────────────────────────────────────────────────
TFT_eSPI tft = TFT_eSPI();
SPIClass touchSPI(HSPI);
XPT2046_Touchscreen ts(TOUCH_CS, TOUCH_IRQ);
Preferences prefs;
WebServer server(80);

// ── Application State ───────────────────────────────────────────────────────
volatile muse_mode_t currentMode = MUSE_MODE_IDLE;
volatile muse_mode_t baseMode = MUSE_MODE_IDLE; // User selected: IDLE
volatile bool isHappyReaction = false;
bool cfgInvert = true; // FIX: CYD ST7789 panel requires inverted display colors
int currentBrightness = 60; // 3..90 %
int ldrFiltered = -1;
int lastAppliedLdr = -1;          // last LDR value that actually changed PWM
unsigned long lastBrightnessTick = 0;
volatile unsigned long reactionStartTime = 0;
volatile unsigned long modeStartTime = 0;
unsigned long lastTouchTime = 0;
unsigned long lastFrameTime = 0;
unsigned long lastClockUpdate = 0;
volatile unsigned long lastHermesHeartbeat = 0;
volatile bool hermesConnected = false;
volatile unsigned long lastMuseStateTime = 0;   // last /api/muse command (LISTEN watchdog)

int lastSec = -1;
int lastMin = -1;
int lastHour = -1;
int lastMday = -1;

#define AVATAR_SIZE 120
#define AVATAR_X 5
#define AVATAR_Y 60

bool manualBrightness = false;
volatile unsigned long lastActivityTime = 0;

// Days of week in English abbreviation
const char *DAYS_OF_WEEK[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };

// ── Weather Data ────────────────────────────────────────────────────────────
struct WeatherData {
    int todayTemp;
    int todayRain;
    int todayIcon; // 0: SUN, 1: CLOUD, 2: RAIN, 3: STORM
    int tomTemp;
    int tomRain;
    int tomIcon;
    bool valid;
};
WeatherData weatherData = { 0, 0, 0, 0, 0, 0, false };

// ── Forward Declarations ────────────────────────────────────────────────────
void switchMode(muse_mode_t mode);
void drawStaticUI();
void updateClockDisplay();
void drawWiFiStatus(bool connected);
void drawBottomStatus();
void drawWeather();
void drawWeatherIcon(int type, int x, int y);
void drawSegClock(const char *hm, bool fullClear);
void drawSignalBars(int x, int y, bool on);
void renderMuseFrame();
void drawHermesSheen(int beam_col);
void showAPSetupScreen();
void setupRestApi();
void setBrightness(int pct);
void autoBrightnessTick();

// ── WiFiManager AP Callback ─────────────────────────────────────────────────
void configModeCallback(WiFiManager *myWiFiManager) {
    showAPSetupScreen();
}

// ============================================================================
// Setup
// ============================================================================
void setup() {
    Serial.begin(115200);
    Serial.println("\n[BOOT] CYD Pixel Clock starting...");

    pinMode(BOOT_BTN, INPUT_PULLUP);

    // 1. Initialize Display
    tft.init();
    tft.setRotation(1); // 320x240 landscape
    tft.setSwapBytes(true); // FIX: Crucial for pushImage 16-bit byte order on ESP32

        // Load inversion preference (Default TRUE for CYD ST7789)
    prefs.begin("cyd_clock", false);
    cfgInvert = prefs.getBool("invert", true);
    tft.invertDisplay(cfgInvert);

    bool cfgBgr = prefs.getBool("bgr", true);
    muse_pixel_set_bgr(cfgBgr);

    // Load cached weather from NVS Flash so screen has weather immediately on boot
    if (prefs.isKey("weather")) {
        if (prefs.getBytes("weather", &weatherData, sizeof(weatherData)) == sizeof(weatherData)) {
            Serial.println("[WEATHER] Cached weather loaded from Flash");
        }
    }

    tft.fillScreen(COLOR_BG);

    // ADC Resolution & Attenuation for LDR on GPIO34 (Full 0 - 3.3V range)
    analogReadResolution(12);
    analogSetPinAttenuation(LDR_PIN, ADC_11db);
    pinMode(LDR_PIN, INPUT);

    // Backlight on CYD via PWM (5kHz, 8-bit resolution)
    ledcAttach(TFT_BL, 5000, 8);
    setBrightness(60); // Initial 60%

    // 2. Initialize Touchscreen
    touchSPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
    ts.begin(touchSPI);
    ts.setRotation(1);

    // 3. Initialize Muse Engine
    muse_pixel_set_size(AVATAR_SIZE);
    switchMode(MUSE_MODE_IDLE);

    // 4. WiFi Setup via WiFiManager (Zero hardcoded secrets)
    WiFiManager wm;
    wm.setAPCallback(configModeCallback);
    wm.setConfigPortalTimeout(180); // 3 minutes timeout if unattended

    bool forcePortal = (digitalRead(BOOT_BTN) == LOW);
    bool wifiConnected = false;

    if (forcePortal) {
        Serial.println("[WIFI] BOOT button pressed - forcing AP mode");
        showAPSetupScreen();
        wifiConnected = wm.startConfigPortal(AP_SSID, AP_PASS);
    } else {
        // Show connecting splash
        tft.fillScreen(COLOR_BG);
        tft.setTextColor(COLOR_WHITE, COLOR_BG);
        tft.setTextDatum(MC_DATUM);
        tft.drawString("Connecting WiFi...", 160, 110, 4);
        tft.drawString(AP_SSID, 160, 145, 2);

        wifiConnected = wm.autoConnect(AP_SSID, AP_PASS);
    }

    // 5. Clear Screen & Draw Initial Layout
    lastActivityTime = millis();
    tft.fillScreen(COLOR_BG);
    drawStaticUI();
    drawWiFiStatus(wifiConnected);

    // 6. Time Synchronization & REST Server
    if (wifiConnected) {
        configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET, NTP_SERVER_1, NTP_SERVER_2);
        Serial.println("[NTP] Time configured via NTP");

        // Start mDNS and REST API Server
        if (MDNS.begin("cyd-muse")) {
            Serial.println("[mDNS] Responder started at http://cyd-muse.local");
        }
        setupRestApi();
        server.begin();
        Serial.println("[HTTP] REST API Server started on port 80");
    }

    lastTouchTime = millis();
    lastClockUpdate = millis();
}

// ============================================================================
// Main Loop
// ============================================================================
void loop() {
    unsigned long now = millis();

    // 0. Handle WebServer Clients
    // NOTE: handleClient() can run API handlers which update lastActivityTime /
    // currentMode to a NEWER millis() than `now`. Re-read the clock afterwards,
    // otherwise (now - lastActivityTime) underflows as unsigned and the idle
    // logic instantly forces SLEEP right after every API call.
    server.handleClient();
    now = millis();

    // 1. Touch Handling
    if (ts.touched()) {
        TS_Point p = ts.getPoint();
        int tx = map(p.x, TS_MINX, TS_MAXX, 0, 320);
        int ty = map(p.y, TS_MINY, TS_MAXY, 0, 240);
        tx = constrain(tx, 0, 319);
        ty = constrain(ty, 0, 239);

        // Filter false touches (require reasonable coordinate range)
        if (p.x < 100 && p.y < 100) {
            // Noise / floating pin ignore
        } else {
            lastTouchTime = now;
            lastActivityTime = now;

            // Special: Tap MUSE logo at top-left (tx < 60 && ty < 24) to toggle display color inversion
            if (tx < 60 && ty < 24) {
                cfgInvert = !cfgInvert;
                tft.invertDisplay(cfgInvert);
                prefs.putBool("invert", cfgInvert);
                Serial.printf("[DISPLAY] Inversion toggled: %d\n", cfgInvert);
                delay(300);
                return;
            }

            // Special: Tap avatar to trigger reaction or wake up
            if (currentMode == MUSE_MODE_SLEEPING || currentMode == MUSE_MODE_BORED) {
                isHappyReaction = false;
                switchMode(baseMode == MUSE_MODE_SLEEPING || baseMode == MUSE_MODE_BORED ? MUSE_MODE_IDLE : baseMode);
            } else {
                if (tx < 132 && ty >= AVATAR_Y && ty < AVATAR_Y + AVATAR_SIZE) {
                    isHappyReaction = true;
                    reactionStartTime = now;
                    switchMode(MUSE_MODE_LISTENING);
                }
            }
            delay(120); // Debounce
        }
    }

    // 2. Idle State Logic — ONLY counts when there is no interaction at all.
    //    While Hermes drives an emotion (THINKING/LAPTOP/LISTEN/...) the idle
    //    timer must never override it; it only applies from a neutral IDLE.
    //    5 min (300s) idle -> BORED, 10 min (600s) idle -> SLEEP.
    //    Math is monotonic-safe: (millis() - lastActivityTime) can underflow as
    //    unsigned right after an API call updates lastActivityTime to a newer
    //    tick than `now` captured earlier in the loop.
    unsigned long idleMs = (millis() >= lastActivityTime) ? (millis() - lastActivityTime) : 0UL;
    unsigned long idleSec = idleMs / 1000UL;

    if (isHappyReaction && (millis() - reactionStartTime) > 3500) {
        // Reaction finished: return to the Hermes-driven base, but never back
        // into a dormant state.
        isHappyReaction = false;
        if (baseMode == MUSE_MODE_SLEEPING || baseMode == MUSE_MODE_BORED) baseMode = MUSE_MODE_IDLE;
        switchMode(baseMode);
    } else if (!isHappyReaction &&
               (currentMode == MUSE_MODE_IDLE || currentMode == MUSE_MODE_BORED)) {
        // NOTE: BORED must be included. The idle ladder has two rungs — if the
        // guard only allowed IDLE, the moment the pet reached BORED at 300s the
        // condition became false (currentMode == 8) and SLEEP at 600s could
        // NEVER fire. Observed on hardware: stuck in BORED from 306s to 720s.
        // Hermes-driven modes (THINKING/LAPTOP/LISTEN) are still excluded, so
        // the user's rule "only count idle when nothing is happening" holds.
        if (idleSec >= 600) {
            baseMode = MUSE_MODE_SLEEPING;
            switchMode(MUSE_MODE_SLEEPING);
        } else if (idleSec >= 300) {
            if (currentMode != MUSE_MODE_BORED) {   // don't restart the same mode
                baseMode = MUSE_MODE_BORED;
                switchMode(MUSE_MODE_BORED);
            }
        } else {
            // Activity resumed (e.g. Hermes posted IDLE): climb back up
            if (currentMode != MUSE_MODE_IDLE) {
                baseMode = MUSE_MODE_IDLE;
                switchMode(MUSE_MODE_IDLE);
            }
        }
    } else if (!isHappyReaction &&
               (currentMode == MUSE_MODE_LISTENING ||
                currentMode == MUSE_MODE_THINKING ||
                currentMode == MUSE_MODE_SPEAKING ||
                currentMode == MUSE_MODE_LAPTOP)) {
        // Stuck-state safety net. Hermes-driven poses are deliberately skipped by
        // the idle ladder above, so a missed IDLE (agent restart, crashed hook,
        // dropped POST) froze the pet on that pose until a manual reboot —
        // "kẹt mãi ở LISTENING, restart thì hết".
        const unsigned long limit = (currentMode == MUSE_MODE_LISTENING)
                                        ? LISTEN_TIMEOUT_MS
                                        : AGENT_MODE_TIMEOUT_MS;
        const unsigned long sinceCmd = millis() - lastMuseStateTime;
        if (!hermesConnected || sinceCmd > limit) {
            Serial.printf("[MUSE] watchdog: mode %d stale (%lus) -> IDLE\n",
                          (int)currentMode, sinceCmd / 1000UL);
            baseMode = MUSE_MODE_IDLE;
            switchMode(MUSE_MODE_IDLE);
        }
    }

    // 3. Render Avatar Frame at 25 FPS (every 40ms)
    if (now - lastFrameTime >= 40) {
        lastFrameTime = now;
        renderMuseFrame();

        // Animate Metallic Light Sheen across "HERMES"
        static int sheenStep = 0;
        sheenStep = (sheenStep + 1) % 65; // 38 frames sweep (~1.5s) + 27 frames rest (~1.1s)
        int beam = (sheenStep < 38) ? sheenStep : -1;
        if (sheenStep <= 38) {
            drawHermesSheen(beam);
        }
    }

    // 4. Update Clock & Date (every 500ms)
    if (now - lastClockUpdate >= 500) {
        lastClockUpdate = now;
        updateClockDisplay();

        // Check Hermes heartbeat timeout (15 seconds)
        if (hermesConnected && (now - lastHermesHeartbeat > 15000)) {
            hermesConnected = false;
            switchMode(MUSE_MODE_IDLE);
            drawBottomStatus();
        }
    }

    // 5. Ambient Light Auto-Brightness Adjustment (every 200ms)
    autoBrightnessTick();
}

// ============================================================================
// UI Rendering Functions
// ============================================================================

// ── 7-segment clock (font #1 thick) — drawn with fillRect, zero font/flash cost
// Segments:  a=top b=top-right c=bottom-right d=bottom e=bottom-left f=top-left g=middle
#define SEG_H      56          // total digit height
#define SEG_W      28          // digit width
#define SEG_T      6           // stroke thickness
#define SEG_GAP    7           // gap between characters
#define SEG_CLOCK_X 166        // left edge; clock block is 146px wide, right edge at 311
#define SEG_CLOCK_Y 46

static void segDigit(char c, int x, int y, uint16_t col) {
    // bit order: a b c d e f g
    uint8_t mask = 0;
    switch (c) {
        case '0': mask = 0b1111110; break;
        case '1': mask = 0b0110000; break;
        case '2': mask = 0b1101101; break;
        case '3': mask = 0b1111001; break;
        case '4': mask = 0b0110011; break;
        case '5': mask = 0b1011011; break;
        case '6': mask = 0b1011111; break;
        case '7': mask = 0b1110000; break;
        case '8': mask = 0b1111111; break;
        case '9': mask = 0b1111011; break;
        default:  return;
    }
    const int half = SEG_H / 2;
    // bit order in every mask above: a=bit6 b=bit5 c=bit4 d=bit3 e=bit2 f=bit1 g=bit0
    if (mask & 0b1000000) tft.fillRect(x + SEG_T, y, SEG_W - 2 * SEG_T, SEG_T, col);              // a
    if (mask & 0b0100000) tft.fillRect(x + SEG_W - SEG_T, y + SEG_T, SEG_T, half - SEG_T, col);   // b
    if (mask & 0b0010000) tft.fillRect(x + SEG_W - SEG_T, y + half, SEG_T, half - SEG_T, col);    // c
    if (mask & 0b0001000) tft.fillRect(x + SEG_T, y + SEG_H - SEG_T, SEG_W - 2 * SEG_T, SEG_T, col); // d
    if (mask & 0b0000100) tft.fillRect(x, y + half, SEG_T, half - SEG_T, col);                    // e
    if (mask & 0b0000010) tft.fillRect(x, y + SEG_T, SEG_T, half - SEG_T, col);                   // f
    if (mask & 0b0000001) tft.fillRect(x + SEG_T, y + half - SEG_T / 2, SEG_W - 2 * SEG_T, SEG_T, col); // g
}

void drawSegClock(const char *hm, bool fullClear) {
    if (fullClear) tft.fillRect(SEG_CLOCK_X, SEG_CLOCK_Y, 320 - SEG_CLOCK_X, SEG_H + 2, COLOR_BG);

    uint16_t col = COLOR_WHITE;
    int x = SEG_CLOCK_X;
    int y = SEG_CLOCK_Y;
    for (int i = 0; hm[i] != '\0'; i++) {
        if (hm[i] == ':') {
            // two square dots, vertically centred like a real 7-seg display
            tft.fillRect(x, y + 18, SEG_T, SEG_T, col);
            tft.fillRect(x, y + 34, SEG_T, SEG_T, col);
            x += SEG_T + SEG_GAP;
        } else {
            // wipe the cell first so changing digits leave no residue
            tft.fillRect(x, y, SEG_W, SEG_H, COLOR_BG);
            segDigit(hm[i], x, y, col);
            x += SEG_W + SEG_GAP;
        }
    }
}

// ── WiFi signal bars: 4 bars, 3px wide, 2px gap, heights 4/7/10/13 ─────────
#define WIFI_BARS_W   18
#define WIFI_BARS_H   13
static const uint8_t WIFI_BAR_H[4] = { 4, 7, 10, 13 };

void drawSignalBars(int x, int y, bool on) {
    uint16_t col = on ? COLOR_WHITE : COLOR_GRAY_DARK;
    for (int i = 0; i < 4; i++) {
        int bh = WIFI_BAR_H[i];
        int bx = x + i * 5;                       // 3px bar + 2px gap
        tft.fillRect(bx, y + (WIFI_BARS_H - bh), 3, bh, col);
    }
}

void switchMode(muse_mode_t mode) {
    currentMode = mode;
    modeStartTime = millis();
}

// 5x7 font bitmaps for "HERMES" to render metallic light sheen sweep
static const uint8_t FONT5x7_H[5] = { 0x7F, 0x08, 0x08, 0x08, 0x7F };
static const uint8_t FONT5x7_E[5] = { 0x7F, 0x49, 0x49, 0x49, 0x41 };
static const uint8_t FONT5x7_R[5] = { 0x7F, 0x09, 0x19, 0x29, 0x46 };
static const uint8_t FONT5x7_M[5] = { 0x7F, 0x02, 0x0C, 0x02, 0x7F };
static const uint8_t FONT5x7_S[5] = { 0x46, 0x49, 0x49, 0x49, 0x31 };

static const uint8_t* const HERMES_CHARS[6] = {
    FONT5x7_H, FONT5x7_E, FONT5x7_R, FONT5x7_M, FONT5x7_E, FONT5x7_S
};

void drawHermesSheen(int beam_col) {
    // beam_col: 0..36 (horizontal column across HERMES), or -1 for resting state
    const int start_x = 7 + 7 * 6; // 49
    const int start_y = 12;

    for (int ci = 0; ci < 6; ci++) {
        const uint8_t *cols = HERMES_CHARS[ci];
        int char_x = start_x + ci * 6;
        for (int cx = 0; cx < 5; cx++) {
            int px_x = char_x + cx;
            uint16_t col;
            if (beam_col >= 0) {
                int dist = abs(px_x - (start_x + beam_col));
                if (dist <= 1) col = COLOR_GOLD_PEAK;
                else if (dist <= 3) col = COLOR_GOLD_SHINE;
                else if (dist <= 5) col = COLOR_GOLD_WARM;
                else col = COLOR_GOLD_BASE;
            } else {
                col = COLOR_GOLD_BASE;
            }

            uint8_t b = cols[cx];
            for (int cy = 0; cy < 7; cy++) {
                if ((b >> cy) & 1) {
                    tft.drawPixel(px_x, start_y + cy, col);
                }
            }
        }
    }
}

// ── Weather Retro Pixel Icons ───────────────────────────────────────────────
static const uint16_t ICON_SUN_DATA[7] = {
    0b001010100,
    0b010101010,
    0b111010111,
    0b011111110,
    0b111010111,
    0b010101010,
    0b001010100
};

static const uint16_t ICON_RAIN_DATA[8] = {
    0b001111000,
    0b011111110,
    0b111111111,
    0b111111111,
    0b011111110,
    0b000000000,
    0b010010010,
    0b001001001
};

static const uint16_t ICON_CLOUD_DATA[7] = {
    0b000111000,
    0b001111100,
    0b011111110,
    0b111111111,
    0b111111111,
    0b011111110,
    0b000000000
};

static const uint16_t ICON_STORM_DATA[8] = {
    0b011111100,
    0b111111110,
    0b011111100,
    0b000110000,
    0b001100000,
    0b000111000,
    0b000011000,
    0b000001000
};

void drawWeatherIcon(int type, int x, int y) {
    const uint16_t *data = NULL;
    int rows = 7;
    uint16_t color = COLOR_WHITE;
    if (type == 0) {
        data = ICON_SUN_DATA;
        color = COLOR_GOLD_WARM;
        rows = 7;
    } else if (type == 1) {
        data = ICON_CLOUD_DATA;
        color = COLOR_GRAY_LIGHT;
        rows = 7;
    } else if (type == 2) {
        data = ICON_RAIN_DATA;
        color = 0x5DFB; // Vibrant cyan
        rows = 8;
    } else if (type == 3) {
        data = ICON_STORM_DATA;
        color = COLOR_GOLD_WARM;
        rows = 8;
    } else {
        return;
    }

    for (int r = 0; r < rows; r++) {
        uint16_t rowBits = data[r];
        for (int c = 0; c < 9; c++) {
            if ((rowBits >> (8 - c)) & 1) {
                uint16_t pcol = color;
                if (type == 2) {
                    pcol = (r < 5) ? COLOR_GRAY_LIGHT : 0x5DFB;
                }
                tft.drawPixel(x + c, y + r, pcol);
            }
        }
    }
}

void drawWeather() {
    // Clear weather area below Date (x: 130..314, y: 178..205)
    tft.fillRect(130, 178, 185, 27, COLOR_BG);
    if (!weatherData.valid) return;

    tft.setTextDatum(TL_DATUM);

    // Format strings
    char tTempStr[8], tRainStr[8], mTempStr[8], mRainStr[8];
    snprintf(tTempStr, sizeof(tTempStr), "%d", weatherData.todayTemp);
    snprintf(tRainStr, sizeof(tRainStr), "%d%%", weatherData.todayRain);
    snprintf(mTempStr, sizeof(mTempStr), "%d", weatherData.tomTemp);
    snprintf(mRainStr, sizeof(mRainStr), "%d%%", weatherData.tomRain);

    // Dynamic width calculation (Font 1 glyph is 6px wide with spacing)
    int w_t_temp = strlen(tTempStr) * 6 + 8; // digits + degree box + C
    int w_t_rain = strlen(tRainStr) * 6;
    int w_today = 9 + 4 + w_t_temp + 4 + w_t_rain; // icon(9) + gap(4) + temp + gap(4) + rain

    int w_m_temp = strlen(mTempStr) * 6 + 8;
    int w_m_rain = strlen(mRainStr) * 6;
    int w_tom = 18 + 4 + 9 + 4 + w_m_temp + 4 + w_m_rain; // "TOM"(18) + gap(4) + icon(9) + gap(4) + temp + gap(4) + rain

    int w_sep = 6 + 1 + 6; // separator gap(6) + line(1) + gap(6) = 13px
    int total_width = w_today + w_sep + w_tom;

    // Right-align flush to edge X = 311 (matching clock, badge, and date above)
    int start_x = 311 - total_width;
    if (start_x < 132) start_x = 132; // Safety buffer: never touch avatar aura

    int y = 186; // Centered vertically in 176..205 band (9px above to date, 10px below to divider)

    // 1. Draw Today Weather
    int cur_x = start_x;
    drawWeatherIcon(weatherData.todayIcon, cur_x, y);
    cur_x += 9 + 4;

    tft.setTextColor(COLOR_WHITE, COLOR_BG);
    tft.drawString(tTempStr, cur_x, y, 1);
    cur_x += strlen(tTempStr) * 6;
    tft.drawRect(cur_x + 1, y - 1, 2, 2, COLOR_WHITE); // Crisp degree symbol
    tft.drawString("C", cur_x + 4, y, 1);
    cur_x += 4 + 6 + 4;

    tft.setTextColor(COLOR_GRAY_MID, COLOR_BG);
    tft.drawString(tRainStr, cur_x, y, 1);
    cur_x += w_t_rain + 6;

    // 2. Draw Subtle Separator
    tft.drawFastVLine(cur_x, y - 1, 11, COLOR_DIVIDER);
    cur_x += 1 + 6;

    // 3. Draw Tomorrow Weather
    tft.setTextColor(0x5DFB, COLOR_BG); // Light cyan
    tft.drawString("TOM", cur_x, y, 1);
    cur_x += 18 + 4;

    drawWeatherIcon(weatherData.tomIcon, cur_x, y);
    cur_x += 9 + 4;

    tft.setTextColor(COLOR_WHITE, COLOR_BG);
    tft.drawString(mTempStr, cur_x, y, 1);
    cur_x += strlen(mTempStr) * 6;
    tft.drawRect(cur_x + 1, y - 1, 2, 2, COLOR_WHITE);
    tft.drawString("C", cur_x + 4, y, 1);
    cur_x += 4 + 6 + 4;

    tft.setTextColor(0x5DFB, COLOR_BG); // Cyan for rain %
    tft.drawString(mRainStr, cur_x, y, 1);
}

void drawStaticUI() {
    // 1. Header — "MUSE X " (white) + "HERMES" (gold sheen)
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(COLOR_WHITE, COLOR_BG);
    tft.drawString("MUSE X ", 7, 12, 1);
    drawHermesSheen(-1);

    // 3. Full-width horizontal dividers (mockup: both span x=4..315)
    tft.drawFastHLine(4, 32, 312, COLOR_DIVIDER);
    tft.drawFastHLine(4, 206, 312, COLOR_DIVIDER);

    drawBottomStatus();
    drawWeather();
}

void drawBottomStatus() {
    // Approved layout: status text in the LEFT column (x 7..74, y 218..226),
    // signal bars in the RIGHT column (x 294..311, y 213..225).
    tft.fillRect(4, 208, 128, 28, COLOR_BG);   // left column
    tft.fillRect(288, 208, 30, 28, COLOR_BG);  // right column, bars only

    tft.setTextDatum(ML_DATUM);
    if (hermesConnected) {
        tft.fillCircle(10, 222, 2, COLOR_GREEN); // Vivid Emerald Green
        tft.setTextColor(COLOR_WHITE, COLOR_BG);
        tft.drawString("LINKED", 17, 222, 1);
    } else {
        tft.fillCircle(10, 222, 2, COLOR_GRAY_MID);
        tft.setTextColor(COLOR_GRAY_MID, COLOR_BG);
        tft.drawString("OFFLINE", 17, 222, 1);
    }

    drawSignalBars(312 - WIFI_BARS_W, 225 - WIFI_BARS_H, hermesConnected);
}

void drawWiFiStatus(bool connected) {
    // Top-right: SSID text only. The signal-bars icon lives in the footer.
    tft.fillRect(140, 4, 172, 24, COLOR_BG);

    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(connected ? COLOR_WHITE : COLOR_GRAY_MID, COLOR_BG);

    if (connected) {
        String ssid = WiFi.SSID();
        if (ssid.length() > 14) ssid = ssid.substring(0, 11) + "...";
        tft.drawString(ssid, 146, 8, 1);

        tft.setTextDatum(TR_DATUM);
        tft.setTextColor(COLOR_GRAY_MID, COLOR_BG);
        tft.drawString("CONNECTED", 312, 8, 1);
    } else {
        tft.drawString("OFFLINE", 146, 8, 1);
        tft.setTextDatum(TR_DATUM);
        tft.setTextColor(COLOR_GRAY_DARK, COLOR_BG);
        tft.drawString("NO WIFI", 312, 8, 1);
    }
}

void updateClockDisplay() {
    time_t nowTime;
    struct tm timeinfo;
    if (!getLocalTime(&timeinfo)) {
        return;
    }

    // Check if time changed
    if (timeinfo.tm_sec == lastSec && timeinfo.tm_min == lastMin) {
        return;
    }

    // 1. Update Hours & Minutes with the 7-segment renderer
    if (timeinfo.tm_min != lastMin || timeinfo.tm_hour != lastHour) {
        lastMin = timeinfo.tm_min;
        lastHour = timeinfo.tm_hour;

        char hmStr[16];
        snprintf(hmStr, sizeof(hmStr), "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
        drawSegClock(hmStr, true);
    }

    // 2. Update Seconds (small, below the 7-seg block, right aligned)
    if (timeinfo.tm_sec != lastSec) {
        lastSec = timeinfo.tm_sec;

        char secStr[8];
        snprintf(secStr, sizeof(secStr), "%02d", timeinfo.tm_sec);

        tft.fillRect(286, 106, 28, 22, COLOR_BG);
        tft.setTextColor(COLOR_RED, COLOR_BG);
        tft.setTextDatum(TR_DATUM);
        tft.drawString(secStr, 312, 108, 2);
    }

    // 3. Update Date & Day (Font 2) — badge + ISO date, right aligned
    if (timeinfo.tm_mday != lastMday) {
        lastMday = timeinfo.tm_mday;

        tft.fillRect(200, 130, 116, 48, COLOR_BG);

        // Day abbreviation badge — OUTLINE box ALWAYS WHITE
        const char *dayStr = DAYS_OF_WEEK[timeinfo.tm_wday];
        bool isSunday = (timeinfo.tm_wday == 0);
        tft.drawRoundRect(269, 132, 42, 20, 2, COLOR_WHITE);
        tft.setTextDatum(MC_DATUM);
        tft.setTextColor(isSunday ? COLOR_RED : COLOR_WHITE, COLOR_BG);
        tft.drawString(dayStr, 291, 141, 2); // Shifted X+1, Y-1 for perfect optical & mathematical center

        // ISO Date String: YYYY-MM-DD — line 2, below the badge
        char dateStr[16];
        snprintf(dateStr, sizeof(dateStr), "%04d-%02d-%02d",
                 timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday);

        tft.setTextDatum(MR_DATUM);
        tft.setTextColor(COLOR_GRAY_LIGHT, COLOR_BG);
        tft.drawString(dateStr, 311, 167, 2);
    }
}

void renderMuseFrame() {
    muse_pose_t pose = {
        .mode = currentMode,
        .t = millis() / 1000.0f,
        .mode_t = (millis() - modeStartTime) / 1000.0f,
        .level = isHappyReaction ? 0.7f : 0.0f,
        .happy = isHappyReaction ? 1.0f : 0.0f
    };

    muse_pixel_render(&pose);

    // Push frame in 8-line strips directly over SPI DMA
    uint16_t line_buffer[AVATAR_SIZE * 8];
    for (int y = 0; y < AVATAR_SIZE; y += 8) {
        muse_pixel_scale(line_buffer, AVATAR_SIZE, 0, AVATAR_SIZE - 1, y, y + 7);
        tft.pushImage(AVATAR_X, AVATAR_Y + y, AVATAR_SIZE, 8, line_buffer);
    }
}

void showAPSetupScreen() {
    tft.fillScreen(COLOR_BG);

    // Divider
    for (int y = 0; y < 240; y += 4) {
        tft.drawPixel(125, y, COLOR_DIVIDER);
        tft.drawPixel(125, y + 1, COLOR_DIVIDER);
    }

    // Left pane
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(COLOR_WHITE, COLOR_BG);
    tft.drawString("MUSE", 8, 6, 2);
    tft.fillRoundRect(70, 6, 45, 14, 2, COLOR_GRAY_DARK);
    tft.setTextDatum(MC_DATUM);
    tft.drawString("HOST", 92, 13, 1);

    tft.fillRoundRect(8, 206, 110, 22, 2, COLOR_GRAY_DARK);
    tft.setTextColor(COLOR_WHITE, COLOR_GRAY_DARK);
    tft.drawString("AP ACTIVE", 63, 217, 2);

    // Right pane
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(COLOR_WHITE, COLOR_BG);
    tft.drawString("WIFI SETUP", 136, 6, 2);
    tft.fillRoundRect(250, 6, 60, 16, 2, COLOR_WHITE);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COLOR_BG, COLOR_WHITE);
    tft.drawString("AP MODE", 280, 14, 1);

    tft.drawFastHLine(136, 26, 174, COLOR_DIVIDER);

    // AP Card
    tft.fillRoundRect(136, 36, 174, 62, 3, COLOR_GRAY_DARK);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(COLOR_GRAY_MID, COLOR_GRAY_DARK);
    tft.drawString("HOTSPOT SSID:", 144, 42, 1);
    tft.setTextColor(COLOR_WHITE, COLOR_GRAY_DARK);
    tft.drawString(AP_SSID, 144, 53, 2);

    tft.setTextColor(COLOR_GRAY_MID, COLOR_GRAY_DARK);
    tft.drawString("CONFIG IP:", 144, 72, 1);
    tft.setTextColor(COLOR_WHITE, COLOR_GRAY_DARK);
    tft.drawString(WiFi.softAPIP().toString(), 144, 83, 2);

    // Instructions
    tft.setTextColor(COLOR_GRAY_LIGHT, COLOR_BG);
    tft.drawString("1. Connect phone to hotspot", 136, 114, 1);
    tft.drawString("2. Open browser or wait pop-up", 136, 132, 1);
    tft.drawString("3. Select WiFi & save password", 136, 150, 1);

    tft.drawFastHLine(136, 214, 174, COLOR_DIVIDER);
    tft.setTextDatum(BL_DATUM);
    tft.setTextColor(COLOR_GRAY_MID, COLOR_BG);
    tft.drawString("WAITING FOR PHONE...", 136, 234, 1);
}

// ============================================================================
// Auto-Brightness Logic (LDR on GPIO34)
// ============================================================================
void setBrightness(int pct) {
    currentBrightness = constrain(pct, BRIGHT_MIN_PCT, BRIGHT_MAX_PCT);
    int duty = (currentBrightness * 255) / 100;
    ledcWrite(TFT_BL, duty);
}

// Map filtered ADC -> backlight %.
// Concave (gamma) curve: bright rooms sit well below max instead of pegging to
// 90%, while dark rooms stay readable rather than dropping to 3%.
int ldrToPercent(int raw) {
    if (raw <= LDR_BRIGHT_ADC) return BRIGHT_MAX_PCT;
    if (raw >= LDR_DARK_ADC)   return BRIGHT_MIN_PCT;

    float ratio = (float)(raw - LDR_BRIGHT_ADC) / (float)(LDR_DARK_ADC - LDR_BRIGHT_ADC);
    float shaped = powf(ratio, LDR_CURVE_GAMMA);   // <1 = concave
    return (int)(BRIGHT_MAX_PCT - shaped * (BRIGHT_MAX_PCT - BRIGHT_MIN_PCT) + 0.5f);
}

void autoBrightnessTick() {
    if (manualBrightness) return; // Controlled manually by Hermes

    unsigned long now = millis();
    if (now - lastBrightnessTick < 200) return;
    lastBrightnessTick = now;

    // Multi-sample LDR ADC (16 samples)
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) {
        sum += analogRead(LDR_PIN);
    }
    int raw = sum / 16;

    // Slow EMA: /8 instead of /4 so a shadow or hand passing by does not
    // swing the panel. 200ms tick -> ~1.2s to settle 63%.
    if (ldrFiltered < 0) {
        ldrFiltered = raw;
    } else {
        ldrFiltered += (raw - ldrFiltered) / 8;
    }

    // Dead-band: ignore small drifts so the backlight does not flicker.
    if (lastAppliedLdr >= 0 && abs(ldrFiltered - lastAppliedLdr) < LDR_DEADBAND) {
        return;
    }

    int targetPct = ldrToPercent(ldrFiltered);
    targetPct = constrain(targetPct, BRIGHT_MIN_PCT, BRIGHT_MAX_PCT);

    // Only touch PWM on a real change (>= 2%), never micro-step
    if (abs(targetPct - currentBrightness) >= 2) {
        setBrightness(targetPct);
        lastAppliedLdr = ldrFiltered;
    }
}

// ============================================================================
// REST API Server for Hermes Remote Control
// ============================================================================
void setupRestApi() {
    // GET /api/status - Query current status
    server.on("/api/status", HTTP_GET, []() {
        JsonDocument doc;
        doc["status"] = "ok";
        doc["version"] = FIRMWARE_VERSION;
        doc["mode"] = (int)currentMode;
        doc["hermes_connected"] = hermesConnected;
        doc["brightness"] = currentBrightness;
        doc["brightness_auto"] = !manualBrightness;
        doc["ldr_raw"] = ldrFiltered;
        doc["ip"] = WiFi.localIP().toString();
        doc["weather_valid"] = weatherData.valid;
        if (weatherData.valid) {
            doc["today_temp"] = weatherData.todayTemp;
            doc["today_rain"] = weatherData.todayRain;
            doc["today_icon"] = weatherData.todayIcon;
            doc["tom_temp"] = weatherData.tomTemp;
            doc["tom_rain"] = weatherData.tomRain;
            doc["tom_icon"] = weatherData.tomIcon;
        }

        String response;
        serializeJson(doc, response);
        server.send(200, "application/json", response);
    });

    // POST /api/brightness - Set brightness level or enable auto mode
    // Body: {"brightness": 10..100} or {"auto": true}
    server.on("/api/brightness", HTTP_POST, []() {
        if (!server.hasArg("plain")) {
            server.send(400, "application/json", "{\"error\":\"Missing body\"}");
            return;
        }

        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, server.arg("plain"));
        if (err) {
            server.send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }

        lastActivityTime = millis();

        if (doc.containsKey("auto") && doc["auto"].as<bool>()) {
            manualBrightness = false;
        } else if (doc.containsKey("brightness")) {
            int b = doc["brightness"].as<int>();
            manualBrightness = true;
            setBrightness(b);
        }

        server.send(200, "application/json", "{\"status\":\"ok\"}");
    });

    // POST /api/muse - Change Muse state / trigger animation
    // Body: {"state": "THINKING" | "LAPTOP" | "HAPPY" | "SLEEP" | "BORED" | "IDLE" | "LISTEN"}
    server.on("/api/muse", HTTP_POST, []() {
        if (!server.hasArg("plain")) {
            server.send(400, "application/json", "{\"error\":\"Missing body\"}");
            return;
        }

        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, server.arg("plain"));
        if (err) {
            server.send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }

        const char *state = doc["state"];
        if (!state) {
            server.send(400, "application/json", "{\"error\":\"Missing state\"}");
            return;
        }
        lastMuseStateTime = millis();   // refresh the LISTEN watchdog

        Serial.printf("[API] Set state: %s\n", state);

        // Mark heartbeat received from Hermes
        lastHermesHeartbeat = millis();
        lastActivityTime = millis();
        if (!hermesConnected) {
            hermesConnected = true;
            drawBottomStatus();
        }

        if (strcmp(state, "THINKING") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_THINKING;
            switchMode(MUSE_MODE_THINKING);
        } else if (strcmp(state, "SPEAKING") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_SPEAKING;
            switchMode(MUSE_MODE_SPEAKING);
        } else if (strcmp(state, "WORKOUT") == 0 || strcmp(state, "EXERCISE") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_WORKOUT;
            switchMode(MUSE_MODE_WORKOUT);
        } else if (strcmp(state, "WALK") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_WALK;
            switchMode(MUSE_MODE_WALK);
        } else if (strcmp(state, "LAPTOP") == 0 || strcmp(state, "WORKING") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_LAPTOP;
            switchMode(MUSE_MODE_LAPTOP);
        } else if (strcmp(state, "HAPPY") == 0 || strcmp(state, "SUCCESS") == 0) {
            isHappyReaction = true;
            reactionStartTime = millis();
            switchMode(MUSE_MODE_LISTENING);
        } else if (strcmp(state, "SLEEP") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_SLEEPING;
            switchMode(MUSE_MODE_SLEEPING);
        } else if (strcmp(state, "BORED") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_BORED;
            switchMode(MUSE_MODE_BORED);
        } else if (strcmp(state, "LISTEN") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_LISTENING;
            switchMode(MUSE_MODE_LISTENING);
        } else if (strcmp(state, "IDLE") == 0) {
            isHappyReaction = false;
            baseMode = MUSE_MODE_IDLE;
            switchMode(MUSE_MODE_IDLE);
        }

        doc.clear();
        doc["status"] = "ok";
        doc["mode"] = (int)currentMode;
        String resp;
        serializeJson(doc, resp);
        server.send(200, "application/json", resp);
    });

    // POST /api/ping - Simple heartbeat ping from Hermes
    server.on("/api/ping", HTTP_POST, []() {
        lastHermesHeartbeat = millis();
        if (!hermesConnected) {
            hermesConnected = true;
            drawBottomStatus();
        }
        server.send(200, "application/json", "{\"status\":\"pong\"}");
    });

    // POST /api/weather - Receive weather forecast for today & tomorrow
    server.on("/api/weather", HTTP_POST, []() {
        if (!server.hasArg("plain")) {
            server.send(400, "application/json", "{\"error\":\"Missing body\"}");
            return;
        }

        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, server.arg("plain"));
        if (err) {
            server.send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }

        lastHermesHeartbeat = millis();
        lastActivityTime = millis();
        if (!hermesConnected) {
            hermesConnected = true;
            drawBottomStatus();
        }

        // Support both nested and flat formats
        if (doc.containsKey("today")) {
            weatherData.todayTemp = doc["today"]["temp"] | 0;
            weatherData.todayRain = doc["today"]["rain"] | 0;
            weatherData.todayIcon = doc["today"]["icon"] | 0;
        } else if (doc.containsKey("t_temp")) {
            weatherData.todayTemp = doc["t_temp"] | 0;
            weatherData.todayRain = doc["t_rain"] | 0;
            weatherData.todayIcon = doc["t_icon"] | 0;
        }

        if (doc.containsKey("tom")) {
            weatherData.tomTemp = doc["tom"]["temp"] | 0;
            weatherData.tomRain = doc["tom"]["rain"] | 0;
            weatherData.tomIcon = doc["tom"]["icon"] | 0;
        } else if (doc.containsKey("m_temp")) {
            weatherData.tomTemp = doc["m_temp"] | 0;
            weatherData.tomRain = doc["m_rain"] | 0;
            weatherData.tomIcon = doc["m_icon"] | 0;
        }

        weatherData.valid = true;
        prefs.putBytes("weather", &weatherData, sizeof(weatherData));
        drawWeather();

        server.send(200, "application/json", "{\"status\":\"ok\"}");
    });
}
