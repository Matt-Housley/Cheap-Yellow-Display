/*
 * Colour reference test for SplitFlapClock
 * Each bar shows the colour name and hex value being used in the app.
 * Report which ones look wrong and what colour they actually appear.
 */
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI       _bus;
  lgfx::Light_PWM     _light;
public:
  LGFX() {
    { auto cfg = _bus.config();
      cfg.spi_host = HSPI_HOST; cfg.spi_mode = 0; cfg.freq_write = 55000000;
      cfg.pin_sclk = 14; cfg.pin_mosi = 13; cfg.pin_miso = 12; cfg.pin_dc = 2;
      _bus.config(cfg); _panel.setBus(&_bus);
    }
    { auto cfg = _panel.config();
      cfg.pin_cs = 15; cfg.pin_rst = -1;
      cfg.panel_width = 240; cfg.panel_height = 320;
      cfg.offset_rotation = 0; cfg.invert = false;
      cfg.rgb_order = false; cfg.bus_shared = true;
      _panel.config(cfg);
    }
    { auto cfg = _light.config();
      cfg.pin_bl = 21; cfg.pwm_channel = 7;
      _light.config(cfg); _panel.setLight(&_light);
    }
    setPanel(&_panel);
  }
};
static LGFX tft;

struct ColourEntry {
  uint16_t    value;
  const char* name;
  const char* expected;
};

static const ColourEntry colours[] = {
  { 0x1081, "COL_BG",      "very dark warm brown/charcoal" }, // RGB( 20, 16, 12) very dark warm charcoal
  { 0x20E2, "COL_FLAP_BK", "dark warm brown (flap body)"   }, // RGB( 35, 28, 18) dark flap body
  { 0x3163, "COL_FLAP_LT", "medium warm brown (flap top)"  }, // RGB( 55, 45, 28) lighter flap top half
  { 0xFD00, "COL_TEXT",    "amber / orange"                 },// RGB(255,160,  0) amber
  { 0x8A80, "COL_TEXT_DIM","dim amber / dark orange"        },// RGB(140, 80,  0) dim amber
  { 0x0000, "COL_SHADOW",  "black"                          },// black
  { 0x39A4, "COL_HINGE",   "dark warm grey"                 },// RGB( 60, 52, 36) warm grey hinge
  { 0xFDE2, "COL_ACCENT",  "bright amber / yellow-orange"   },// RGB(255,190, 20) bright amber
};
static const int NUM_COLOURS = sizeof(colours) / sizeof(colours[0]);

void drawBars()
{
  int barH = 240 / NUM_COLOURS;  // 30px each

  for (int i = 0; i < NUM_COLOURS; i++) {
    int y = i * barH;
    // Fill bar with the colour
    tft.fillRect(0, y, 320, barH - 1, colours[i].value);
    // Label — use black or white depending on brightness
    // For dark colours use white text, for light use black
    bool dark = (colours[i].value < 0x8000);
    uint16_t textCol = dark ? 0xFFFF : 0x0000;
    tft.setTextColor(textCol, colours[i].value);
    tft.setTextSize(1);
    tft.setCursor(4, y + 2);
    tft.printf("%-14s 0x%04X", colours[i].name, colours[i].value);
    tft.setCursor(4, y + 12);
    tft.print(colours[i].expected);
    Serial.printf("%s: 0x%04X — expected: %s\n",
                  colours[i].name, colours[i].value, colours[i].expected);
  }
}

void setup() {
  Serial.begin(115200);
  tft.init();
  tft.setRotation(1);
  tft.setBrightness(200);
  tft.fillRect(0, 0, 320, 240, 0x0000);

  drawBars();

}
void loop() {}
