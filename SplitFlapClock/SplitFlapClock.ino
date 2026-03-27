/*
 * ============================================================
 *  Split Flap Clock — ESP32 + ILI9341 320×240 + XPT2046
 *  Libraries: LovyanGFX, WiFiManager (tzapu), NTPClient
 * ============================================================
 *
 *  Wiring (common SPI — adjust pins to match your board):
 *    ILI9341 DC   → GPIO 2
 *    ILI9341 CS   → GPIO 15
 *    ILI9341 RST  → GPIO 4
 *    XPT2046 CS   → GPIO 5   (touch CS, separate from TFT CS)
 *    XPT2046 IRQ  → GPIO 36  (optional — not used in polling mode)
 *    SPI MOSI     → GPIO 23
 *    SPI MISO     → GPIO 19
 *    SPI CLK      → GPIO 18
 *    BL / LED     → GPIO 21  (or tie to 3.3 V)
 *
 *  Behaviour:
 *    1. Splash screen  — "SPLIT FLAP CLOCK" flips in character by character
 *    2. WiFi screen    — "CONNECT WIFI"  + AP name / IP flip in
 *                        WiFiManager opens AP; tap screen to re-trigger if needed
 *    3. Clock screen   — HH:MM fills the display; digits animate like real flaps
 *                        when a digit changes.  Flap cycle runs at ~120 ms/step,
 *                        12 steps per digit change (fast flick through intermediates).
 *
 *  NTP:  UTC, no DST offset.  Re-syncs every 60 s.
 * ============================================================
 */

// ── Board-specific pin config ────────────────────────────────
#define TFT_DC    2
#define TFT_CS   15
#define TFT_RST   -1
#define TFT_BL   21
#define TS_CS     33
#define TS_IRQ   36

// ── LovyanGFX config (must come before #include) ─────────────
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341  _panel;
  lgfx::Bus_SPI        _bus;
  lgfx::Light_PWM      _light;
  lgfx::Touch_XPT2046  _touch;
public:
  LGFX() {
    { // SPI bus
      auto cfg = _bus.config();
      cfg.spi_host   = HSPI_HOST;
      cfg.spi_mode   = 0;
      cfg.freq_write = 55000000;
      cfg.freq_read  = 20000000;
      cfg.spi_3wire  = false;
      cfg.use_lock   = true;
      cfg.dma_channel= 1;
      cfg.pin_sclk   = 14;
      cfg.pin_mosi   = 13;
      cfg.pin_miso   = 12;
      cfg.pin_dc     = TFT_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    { // Panel
      auto cfg = _panel.config();
      cfg.pin_cs   = TFT_CS;
      cfg.pin_rst  = TFT_RST;
      cfg.pin_busy = -1;
      cfg.panel_width  = 240;
      cfg.panel_height = 320;
      cfg.offset_x     = 0;
      cfg.offset_y     = 0;
      cfg.offset_rotation = 0;   // landscape
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable     = true;
      cfg.invert       = false;
      cfg.rgb_order    = false;
      cfg.dlen_16bit   = false;
      cfg.bus_shared   = true;
      _panel.config(cfg);
    }
    { // Backlight
      auto cfg = _light.config();
      cfg.pin_bl      = TFT_BL;
      cfg.invert      = false;
      cfg.freq        = 44100;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    { // Touch
      auto cfg = _touch.config();
      cfg.x_min      = 300;
      cfg.x_max      = 3900;
      cfg.y_min      = 200;
      cfg.y_max      = 3700;
      cfg.pin_int    = TS_IRQ;
      cfg.bus_shared = true;
      cfg.offset_rotation = 0;
      cfg.spi_host   = VSPI_HOST;
      cfg.freq       = 2500000;
      cfg.pin_sclk   = 25;
      cfg.pin_mosi   = 32;
      cfg.pin_miso   = 39;
      cfg.pin_cs     = TS_CS;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};

static LGFX tft;

// ── Other libraries ──────────────────────────────────────────
#include <WiFi.h>
#include <WiFiManager.h>          // tzapu/WiFiManager
#include <NTPClient.h>
#include <WiFiUDP.h>

// ── Colour palette ───────────────────────────────────────────
// Departure-board amber / orange on near-black
// RGB565 for direct tft calls (confirmed correct by hardware test)
#define COL_BG         0x1081   // RGB( 20, 16, 12) dark charcoal
#define COL_FLAP_BK    0x20E2   // RGB( 35, 28, 18) dark flap body
#define COL_FLAP_LT    0x3163   // RGB( 55, 45, 28) lighter flap top
#define COL_TEXT       0xFD00   // RGB(255,160,  0) amber
#define COL_TEXT_DIM   0x8A80   // RGB(140, 80,  0) dim amber
#define COL_SHADOW     0x0000   // black
#define COL_HINGE      0x39A4   // RGB( 60, 52, 36) warm grey hinge
#define COL_ACCENT     0xFDE2   // RGB(255,190, 20) bright amber
#define COL_UI_TEXT    0xFD00   // amber
#define COL_UI_DIM     0x8A80   // dim amber

// RGB888 for sprite calls — sprites need color888(r,g,b) not raw RGB565
// These match the RGB565 values above exactly.
#define C888_FLAP_BK  _ts.color888( 35, 28, 18)
#define C888_FLAP_LT  _ts.color888( 55, 45, 28)
#define C888_TEXT     _ts.color888(255,160,  0)
#define C888_TEXT_DIM _ts.color888(140, 80,  0)

// ── Charset for flap animation ───────────────────────────────
// We cycle through these when "flipping" to a target char
static const char FLAP_CHARS[] =
  " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:-./";
static const int  FLAP_COUNT = sizeof(FLAP_CHARS) - 1; // -1 for '\0'

// ── Digit layout  (4 large flap tiles on screen) ────────────
// Screen: 320 wide × 240 tall, landscape
// We show 2 digit groups (HH and MM) with a colon between.
// Each digit tile: 72 × 120 px.  Gap between digits: 4 px.
// Colon zone: 24 px.  Total: 72+4+72+24+72+4+72 = 320 ✓

struct Tile {
  int16_t x, y, w, h;
};

static const int  TILE_W  = 72;
static const int  TILE_H  = 120;
static const int  TILE_Y  = (240 - TILE_H) / 2;   // 60
static const int  GAP     = 4;
static const int  COLON_W = 20;  // 4*72+3*4+20=320px

static Tile tiles[4] = {
  { 0,              TILE_Y, TILE_W, TILE_H }, // H tens
  { TILE_W + GAP,   TILE_Y, TILE_W, TILE_H }, // H units
  { TILE_W*2 + GAP*2 + COLON_W,       TILE_Y, TILE_W, TILE_H }, // M tens
  { TILE_W*3 + GAP*3 + COLON_W,       TILE_Y, TILE_W, TILE_H }, // M units
};

// Colon centre X
static const int COLON_X = TILE_W*2 + GAP*2 + COLON_W/2;

// ── Flap animation state per digit ───────────────────────────
struct FlapState {
  char  current;   // char currently displayed
  char  target;    // char we're animating toward
  int   charIdx;   // index in FLAP_CHARS of 'current'
  int   targetIdx; // index in FLAP_CHARS of 'target'
  float phase;     // 0.0 → 1.0 within current step
  bool  animating;
  int   stepsLeft; // how many intermediate chars remain
};

static FlapState flapState[4];

// ── NTP ──────────────────────────────────────────────────────
static WiFiUDP   ntpUDP;
static NTPClient ntpClient(ntpUDP, "pool.ntp.org", 0, 60000);

// ── State machine ────────────────────────────────────────────
enum AppState { STATE_SPLASH, STATE_WIFI, STATE_CLOCK };
static AppState appState = STATE_SPLASH;

// ── Splash / WiFi text animation ─────────────────────────────
struct TextFlap {
  char  target;
  char  current;
  bool  done;
  int   cyclesLeft;
};

static const char SPLASH_TEXT[] = "SPLIT-FLAP";   // 10 chars
static const char WIFI_LINE1[]  = "CONNECT WIFI";
static const char WIFI_LINE2[]  = "AP:SplitFlap"; // shown after manager starts

static TextFlap   splashFlaps[12];
static int        splashLen = 0;

static TextFlap   wifiFlaps1[16];
static TextFlap   wifiFlaps2[16];
static int        wifiLen1 = 0;
static int        wifiLen2 = 0;

static bool       wifiManagerStarted = false;
static bool       wifiConnected      = false;
static String     wifiAPName         = "SplitFlapClock";

// ── Timing ───────────────────────────────────────────────────
static unsigned long lastStepMs       = 0;
static const int     FLAP_STEP_MS     = 80;   // ms per flap step (clock)
static const int     SPLASH_STEP_MS   = 55;   // faster for text
static const int     CHAR_STAGGER_MS  = 120;  // stagger between chars

static unsigned long splashStartMs    = 0;
static int           splashPhase      = 0;    // which char is currently being triggered

static unsigned long wifiStartMs      = 0;

// ── Last displayed time ───────────────────────────────────────
static int  lastHour  = -1;
static int  lastMin   = -1;

// ═════════════════════════════════════════════════════════════
// Helpers: find char in FLAP_CHARS
// ═════════════════════════════════════════════════════════════
int flapCharIndex(char c) {
  for (int i = 0; i < FLAP_COUNT; i++) {
    if (FLAP_CHARS[i] == c) return i;
  }
  return 0; // space
}

// ═════════════════════════════════════════════════════════════
// Drawing: single large flap tile
//
//  A split-flap has:
//    • Static top-half showing top of current char
//    • Static bottom-half showing bottom of PREVIOUS char
//    • Animated flap that falls from mid (0°) to down (90°):
//        phase 0.0 → flap is horizontal (covers top half, shows top of OLD)
//        phase 0.5 → flap is 45° (partially fallen)
//        phase 1.0 → flap is vertical (reveals top of NEW, bottom still old)
//    Then we swap: bottom half now shows new char, no flap visible.
// ═════════════════════════════════════════════════════════════

// Draw a single character centred in the tile at given x,y,w,h
// half=0 → draw only top half pixels, half=1 → bottom half, half=2 → both
// Shared sprite — avoids setClipRect which corrupts panel colour state
static LGFX_Sprite _ts(&tft);

// fgCol888 and bgCol888 must be color888(r,g,b) values, not raw RGB565.
void drawTileChar(int16_t tx, int16_t ty, int16_t tw, int16_t th,
                  char c, uint32_t fgCol888, uint32_t bgCol888, int half) {
  // Scale 11: glyph 66x88px fits inside 72x120px tile (scale 14 = 84px, overflows)
  const int SCALE  = 11;
  const int CHAR_W = 6 * SCALE;
  const int CHAR_H = 8 * SCALE;

  // Sprite covers one half of the tile
  int16_t sprH = th / 2;
  int16_t sprY = (half == 0) ? ty : ty + sprH;

  // Cursor centred in full tile height; offset for bottom half
  int16_t cx = (tw - CHAR_W) / 2;
  int16_t cy = (th - CHAR_H) / 2 - (half == 1 ? sprH : 0);

  _ts.createSprite(tw, sprH);
  _ts.fillSprite(bgCol888);
  _ts.setTextColor(fgCol888, bgCol888);
  _ts.setTextSize(SCALE);
  _ts.setCursor(cx, cy);
  _ts.print(c);
  _ts.pushSprite(tx, sprY);
  _ts.deleteSprite();
}

// Draw a complete static flap tile (no animation)
void drawStaticTile(int16_t tx, int16_t ty, int16_t tw, int16_t th, char c) {
  int16_t midY = ty + th / 2;

  drawTileChar(tx, ty, tw, th, c, C888_TEXT, C888_FLAP_LT, 0);
  drawTileChar(tx, ty, tw, th, c, C888_TEXT, C888_FLAP_BK, 1);

  // Hinge line
  tft.drawFastHLine(tx, midY,   tw, COL_SHADOW);
  tft.drawFastHLine(tx, midY+1, tw, COL_HINGE);
  tft.drawFastHLine(tx, midY+2, tw, COL_SHADOW);

  // Thin highlight on top edge
  tft.drawFastHLine(tx, ty,     tw, COL_ACCENT);
  // Shadow on bottom edge
  tft.drawFastHLine(tx, ty+th-1,tw, COL_SHADOW);
  // Side shadows
  tft.drawFastVLine(tx,       ty, th, COL_SHADOW);
  tft.drawFastVLine(tx+tw-1,  ty, th, COL_SHADOW);
}

// Draw animated flap tile.
// oldChar = leaving, newChar = arriving, phase 0→1
void drawAnimatedTile(int16_t tx, int16_t ty, int16_t tw, int16_t th,
                      char oldChar, char newChar, float phase) {

  int16_t midY = ty + th / 2;

  drawTileChar(tx, ty, tw, th, oldChar, C888_TEXT, C888_FLAP_BK, 1);
  drawTileChar(tx, ty, tw, th, newChar, C888_TEXT, C888_FLAP_LT, 0);

  // The falling flap covers the top half.
  // phase 0 → flap covers all of top half (flapH = th/2)
  // phase 1 → flap is gone (flapH = 0)
  int16_t flapH = (int16_t)((1.0f - phase) * (th / 2));

  if (flapH > 0) {
    int16_t flapY = midY - flapH;
    const int SCALE  = 11;
    const int CHAR_W = 6 * SCALE;
    const int CHAR_H = 8 * SCALE;
    int16_t cx = (tw - CHAR_W) / 2;
    int16_t cy = (th - CHAR_H) / 2 - (th/2 - flapH);
    _ts.createSprite(tw, flapH);
    _ts.fillSprite(C888_FLAP_BK);
    _ts.setTextColor(C888_TEXT_DIM, C888_FLAP_BK);
    _ts.setTextSize(SCALE);
    _ts.setCursor(cx, cy);
    _ts.print(oldChar);
    _ts.pushSprite(tx, flapY);
    _ts.deleteSprite();
    tft.drawFastHLine(tx, midY - flapH,     tw, COL_SHADOW);
    tft.drawFastHLine(tx, midY - flapH + 1, tw, COL_ACCENT);
  }

  // Hinge
  tft.drawFastHLine(tx, midY,   tw, COL_SHADOW);
  tft.drawFastHLine(tx, midY+1, tw, COL_HINGE);
  tft.drawFastHLine(tx, midY+2, tw, COL_SHADOW);

  // Border
  tft.drawFastHLine(tx, ty,     tw, COL_ACCENT);
  tft.drawFastHLine(tx, ty+th-1,tw, COL_SHADOW);
  tft.drawFastVLine(tx,       ty, th, COL_SHADOW);
  tft.drawFastVLine(tx+tw-1,  ty, th, COL_SHADOW);
}

// ═════════════════════════════════════════════════════════════
// Clock colon (two dots, amber)
// ═════════════════════════════════════════════════════════════
void drawColon() {
  int16_t cx = COLON_X;
  int16_t cy = TILE_Y + TILE_H / 2;
  int16_t r  = 7;
  int16_t gap= 22;
  tft.fillCircle(cx, cy - gap, r, COL_TEXT);
  tft.fillCircle(cx, cy + gap, r, COL_TEXT);
}

// ═════════════════════════════════════════════════════════════
// Initialise a digit's FlapState to a given char (no animation)
// ═════════════════════════════════════════════════════════════
void initFlapState(int i, char c) {
  flapState[i].current   = c;
  flapState[i].target    = c;
  flapState[i].charIdx   = flapCharIndex(c);
  flapState[i].targetIdx = flapCharIndex(c);
  flapState[i].phase     = 0.0f;
  flapState[i].animating = false;
  flapState[i].stepsLeft = 0;
}

// ─── Set a new target for a digit, kicking off the flap chain ─
void setFlapTarget(int i, char newTarget) {
  if (flapState[i].animating && flapState[i].target == newTarget) return;
  flapState[i].target    = newTarget;
  flapState[i].targetIdx = flapCharIndex(newTarget);
  if (!flapState[i].animating) {
    // compute how many steps forward we need to cycle
    int steps = flapState[i].targetIdx - flapState[i].charIdx;
    if (steps <= 0) steps += FLAP_COUNT;
    flapState[i].stepsLeft = steps;
    flapState[i].animating = true;
    flapState[i].phase = 0.0f;
  }
}

// ─── Step all flap animations (call every FLAP_STEP_MS) ──────
bool stepFlapAnimations() {
  bool any = false;
  for (int i = 0; i < 4; i++) {
    if (!flapState[i].animating) continue;
    any = true;
    flapState[i].phase += 0.25f;   // 4 sub-steps per character step
    if (flapState[i].phase >= 1.0f) {
      flapState[i].phase = 0.0f;
      // Advance one char
      flapState[i].charIdx = (flapState[i].charIdx + 1) % FLAP_COUNT;
      flapState[i].current = FLAP_CHARS[flapState[i].charIdx];
      flapState[i].stepsLeft--;
      if (flapState[i].stepsLeft <= 0) {
        flapState[i].current   = flapState[i].target;
        flapState[i].charIdx   = flapState[i].targetIdx;
        flapState[i].animating = false;
      }
    }
  }
  return any;
}

// ─── Render all four clock digit tiles ────────────────────────
void renderClockTiles() {
  for (int i = 0; i < 4; i++) {
    Tile& t = tiles[i];
    if (flapState[i].animating) {
      // next char in sequence
      int nextIdx = (flapState[i].charIdx + 1) % FLAP_COUNT;
      char nextC  = FLAP_CHARS[nextIdx];
      drawAnimatedTile(t.x, t.y, t.w, t.h, flapState[i].current, nextC, flapState[i].phase);
    } else {
      drawStaticTile(t.x, t.y, t.w, t.h, flapState[i].current);
    }
  }
  drawColon();
}

// ═════════════════════════════════════════════════════════════
// Splash / WiFi text animation
// Small tiles for text messages — drawn in two rows
// ═════════════════════════════════════════════════════════════

// Small tiles for splash/wifi: scale 4 -> glyph 24x32 fits in 28x44 tile
static const int S_TILE_W = 28;
static const int S_TILE_H = 44;
static const int S_SCALE  = 4;

void drawSmallTileChar(int16_t tx, int16_t ty, int16_t tw, int16_t th, char c,
                       uint32_t fgCol888, uint32_t bgCol888, int half) {
  const int CHAR_W = 6 * S_SCALE;
  const int CHAR_H = 8 * S_SCALE;
  int16_t sprH = th / 2;
  int16_t sprY = (half == 0) ? ty : ty + sprH;
  int16_t cx   = (tw - CHAR_W) / 2;
  int16_t cy   = (th - CHAR_H) / 2 - (half == 1 ? sprH : 0);
  _ts.createSprite(tw, sprH);
  _ts.fillSprite(bgCol888);
  _ts.setTextColor(fgCol888, bgCol888);
  _ts.setTextSize(S_SCALE);
  _ts.setCursor(cx, cy);
  _ts.print(c);
  _ts.pushSprite(tx, sprY);
  _ts.deleteSprite();
}

void drawSmallStaticTile(int16_t tx, int16_t ty, int16_t tw, int16_t th, char c) {
  int16_t midY = ty + th / 2;
  drawSmallTileChar(tx, ty, tw, th, c, C888_TEXT, C888_FLAP_LT, 0);
  drawSmallTileChar(tx, ty, tw, th, c, C888_TEXT, C888_FLAP_BK, 1);
  tft.drawFastHLine(tx, midY,   tw, COL_SHADOW);
  tft.drawFastHLine(tx, midY+1, tw, COL_HINGE);
  tft.drawFastHLine(tx, ty,     tw, COL_ACCENT);
  tft.drawFastVLine(tx,      ty, th, COL_SHADOW);
  tft.drawFastVLine(tx+tw-1, ty, th, COL_SHADOW);
}

void drawSmallAnimTile(int16_t tx, int16_t ty, int16_t tw, int16_t th,
                       char oldC, char newC, float phase) {
  int16_t midY = ty + th / 2;
  drawSmallTileChar(tx, ty, tw, th, oldC, C888_TEXT, C888_FLAP_BK, 1);
  drawSmallTileChar(tx, ty, tw, th, newC, C888_TEXT, C888_FLAP_LT, 0);
  int16_t flapH = (int16_t)((1.0f - phase) * (th / 2));
  if (flapH > 0) {
    int16_t flapY = midY - flapH;
    const int CHAR_W = 6 * S_SCALE;
    const int CHAR_H = 8 * S_SCALE;
    int16_t cx = (tw - CHAR_W) / 2;
    int16_t cy = (th - CHAR_H) / 2 - (th/2 - flapH);
    _ts.createSprite(tw, flapH);
    _ts.fillSprite(C888_FLAP_BK);
    _ts.setTextColor(C888_TEXT_DIM, C888_FLAP_BK);
    _ts.setTextSize(S_SCALE);
    _ts.setCursor(cx, cy);
    _ts.print(oldC);
    _ts.pushSprite(tx, flapY);
    _ts.deleteSprite();
    tft.drawFastHLine(tx, midY - flapH, tw, COL_SHADOW);
  }
  tft.drawFastHLine(tx, midY,   tw, COL_SHADOW);
  tft.drawFastHLine(tx, midY+1, tw, COL_HINGE);
  tft.drawFastHLine(tx, ty,     tw, COL_ACCENT);
  tft.drawFastVLine(tx,      ty, th, COL_SHADOW);
  tft.drawFastVLine(tx+tw-1, ty, th, COL_SHADOW);
}

// ─── Animate a TextFlap array — call every SPLASH_STEP_MS ────
// Returns true if any char is still animating
bool stepTextFlaps(TextFlap* flaps, int len) {
  bool any = false;
  for (int i = 0; i < len; i++) {
    if (flaps[i].done) continue;
    if (flaps[i].cyclesLeft <= 0) { flaps[i].done = true; continue; }
    any = true;
    flaps[i].cyclesLeft--;
    // advance current towards target
    int ci = flapCharIndex(flaps[i].current);
    int ti = flapCharIndex(flaps[i].target);
    if (ci != ti) {
      ci = (ci + 1) % FLAP_COUNT;
      flaps[i].current = FLAP_CHARS[ci];
    } else {
      flaps[i].done = true;
    }
  }
  return any;
}

// Initialise a TextFlap row from a string, with cascading delays
void initTextFlaps(TextFlap* flaps, int& len, const char* text) {
  len = strlen(text);
  for (int i = 0; i < len; i++) {
    flaps[i].target     = text[i];
    flaps[i].current    = ' ';
    flaps[i].done       = false;
    // start each char after a stagger; cyclesLeft encodes the delay
    // before actually moving (we'll count down silently)
    int startDelay = i * 3;   // 3 cycles per char of delay
    int steps = flapCharIndex(text[i]) + startDelay + 2;
    flaps[i].cyclesLeft = steps;
  }
}

// Render a TextFlap row centred on screen at given Y
void renderTextRow(TextFlap* flaps, int len, int16_t rowY) {
  int16_t totalW = len * S_TILE_W + (len - 1) * 2; // 2 px gap
  int16_t startX = (320 - totalW) / 2;
  for (int i = 0; i < len; i++) {
    int16_t tx = startX + i * (S_TILE_W + 2);
    // Determine progress: if cyclesLeft is still in "delay" zone show space
    char c = flaps[i].current;
    char prev = (i == 0 || flaps[i].done) ? c : FLAP_CHARS[(flapCharIndex(c) - 1 + FLAP_COUNT) % FLAP_COUNT];
    if (flaps[i].done) {
      drawSmallStaticTile(tx, rowY, S_TILE_W, S_TILE_H, c);
    } else {
      // simple phase = 0.5 (mid-flip) for moving chars
      float ph = flaps[i].cyclesLeft > 0 ? 0.3f : 0.7f;
      drawSmallAnimTile(tx, rowY, S_TILE_W, S_TILE_H, prev, c, ph);
    }
  }
}

// ═════════════════════════════════════════════════════════════
// Splash screen
// ═════════════════════════════════════════════════════════════
void startSplash() {
  tft.fillRect(0, 0, 320, 240, COL_BG);
  initTextFlaps(splashFlaps, splashLen, SPLASH_TEXT);
  initTextFlaps(wifiFlaps1,  wifiLen1,  "CLOCK");
  tft.setTextColor(COL_UI_DIM, COL_BG);
  tft.setTextSize(1);
  tft.setCursor(4, 4);   tft.print("DEPARTURES");
  tft.setCursor(4, 220); tft.print("ESP32 NTP CLOCK");
  splashStartMs = millis();
  appState = STATE_SPLASH;
}

void updateSplash() {
  unsigned long now = millis();
  static unsigned long lastStep = 0;
  if (now - lastStep < (unsigned long)SPLASH_STEP_MS) return;
  lastStep = now;

  stepTextFlaps(splashFlaps, splashLen);
  stepTextFlaps(wifiFlaps1,  wifiLen1);
  renderTextRow(splashFlaps, splashLen, 80);
  renderTextRow(wifiFlaps1,  wifiLen1,  130);

  // Transition after both rows done and 2 s elapsed
  bool done = true;
  for (int i = 0; i < splashLen; i++) if (!splashFlaps[i].done) { done = false; break; }
  if (done) for (int i = 0; i < wifiLen1; i++) if (!wifiFlaps1[i].done) { done = false; break; }

  if (done && (now - splashStartMs > 3000)) {
    startWifiScreen();
  }
}

// ═════════════════════════════════════════════════════════════
// WiFi screen
// ═════════════════════════════════════════════════════════════
void startWifiScreen() {
  tft.fillRect(0, 0, 320, 240, COL_BG);
  initTextFlaps(wifiFlaps1, wifiLen1, "CONNECT  WIFI");
  initTextFlaps(wifiFlaps2, wifiLen2, "AP:SPLITFLAPCLOCK");
  tft.setTextColor(COL_UI_DIM, COL_BG);
  tft.setTextSize(1);
  tft.setCursor(4, 4);   tft.print("NETWORK");
  tft.setCursor(4, 220); tft.print("JOIN AP TO CONFIGURE WIFI ");
  wifiStartMs = millis();
  appState = STATE_WIFI;
}

// WiFiManager save callback
static bool wifiSaveFlag = false;
void wifiSaveCallback() {
  wifiSaveFlag = true;
}

void updateWifi() {
  unsigned long now = millis();
  static unsigned long lastStep = 0;
  if (now - lastStep < (unsigned long)SPLASH_STEP_MS) return;
  lastStep = now;

  stepTextFlaps(wifiFlaps1, wifiLen1);
  stepTextFlaps(wifiFlaps2, wifiLen2);
  renderTextRow(wifiFlaps1, wifiLen1, 70);
  renderTextRow(wifiFlaps2, wifiLen2, 120);
  static int spinner = 0;
  const char* spin = "|/-\\";
  tft.fillRect(150, 180, 12, 16, COL_BG);
  tft.setTextColor(COL_ACCENT, COL_BG);
  tft.setTextSize(2);
  tft.setCursor(150, 180);
  tft.print(spin[spinner % 4]);
  spinner++;
  tft.setTextColor(COL_UI_DIM, COL_BG);
  tft.setTextSize(1);
  tft.setCursor(4, 220);
  tft.print(wifiConnected ? "CONNECTED - SYNCING NTP   " : "JOIN AP TO CONFIGURE WIFI ");
}

// ═════════════════════════════════════════════════════════════
// Clock screen update
// ═════════════════════════════════════════════════════════════
void startClock() {
  tft.fillRect(0, 0, 320, 240, COL_BG);
  int h = ntpClient.getHours(), m = ntpClient.getMinutes();
  lastHour = h; lastMin = m;
  char digits[4] = { (char)('0'+h/10),(char)('0'+h%10),(char)('0'+m/10),(char)('0'+m%10) };
  for (int i = 0; i < 4; i++) {
    initFlapState(i, digits[i]);
    drawStaticTile(tiles[i].x, tiles[i].y, tiles[i].w, tiles[i].h, digits[i]);
  }
  drawColon();
  appState = STATE_CLOCK;
}

void setClockTime(int hour, int minute) {
  char digits[4];
  digits[0] = '0' + (hour   / 10);
  digits[1] = '0' + (hour   % 10);
  digits[2] = '0' + (minute / 10);
  digits[3] = '0' + (minute % 10);
  for (int i = 0; i < 4; i++) {
    if (flapState[i].target != digits[i]) {
      setFlapTarget(i, digits[i]);
    }
  }
}

void updateClock() {
  unsigned long now = millis();
  static unsigned long lastFlap = 0;

  // NTP refresh
  ntpClient.update();

  // Check if time has changed
  int h = ntpClient.getHours();
  int m = ntpClient.getMinutes();
  if (h != lastHour || m != lastMin) {
    lastHour = h;
    lastMin  = m;
    setClockTime(h, m);
  }

  // Step animations at FLAP_STEP_MS / 4 (we use 4 sub-steps)
  if (now - lastFlap >= (unsigned long)(FLAP_STEP_MS / 4)) {
    lastFlap = now;
    bool changed = stepFlapAnimations();
    if (changed || lastHour < 0) {
      renderClockTiles();
    }
  }
}

// ═════════════════════════════════════════════════════════════
// Setup & loop
// ═════════════════════════════════════════════════════════════

static WiFiManager wifiManager;
static bool wifiManagerLaunched = false;

void setup() {
  Serial.begin(115200);
  delay(100);

  tft.init();
  tft.setRotation(1);            // landscape — adjust if needed (0/2 = portrait)
  tft.setBrightness(200);
  tft.fillRect(0, 0, 320, 240, COL_BG);

  startSplash();
}

void loop() {
  switch (appState) {

    case STATE_SPLASH:
      updateSplash();
      break;

    case STATE_WIFI:
      // Launch WiFiManager once
      if (!wifiManagerLaunched) {
        wifiManagerLaunched = true;
        wifiManager.setSaveConfigCallback(wifiSaveCallback);
        wifiManager.setConfigPortalTimeout(180);    // 3 min timeout
        // autoConnect is blocking until connected or timeout
        // We call it here; the display keeps updating via the
        // wifiManager process() loop called inside autoConnect.
        // For a fully non-blocking experience, use startConfigPortal()
        // and call process() manually — shown below.
        bool connected = wifiManager.autoConnect(wifiAPName.c_str());
        if (connected) {
          wifiConnected = true;
          ntpClient.begin();
          ntpClient.update();
          // Animate "CONNECTED" into line 2
          initTextFlaps(wifiFlaps2, wifiLen2, "CONNECTED!  ");
          delay(2000);
          startClock();
          break;
        } else {
          // Timed out — restart or show error
          initTextFlaps(wifiFlaps2, wifiLen2, "TIMEOUT-RETRY");
          delay(3000);
          wifiManagerLaunched = false; // retry
        }
      }
      updateWifi();
      break;

    case STATE_CLOCK:
      updateClock();
      break;
  }
}
