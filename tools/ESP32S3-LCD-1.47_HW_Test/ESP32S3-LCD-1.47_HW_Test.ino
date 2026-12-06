// KeyNest hardware test for the Waveshare ESP32-S3-LCD-1.47 (ST7789, 172x320)
// Purpose: confirm screen, backlight polarity, colors, screen offset and the BOOT button
// before flashing the real firmware.
//
// Library needed (Library Manager): "GFX Library for Arduino" by Moon On Our Nation
// Tools menu: Board = ESP32S3 Dev Module, USB CDC On Boot = Enabled, Flash Size = 16MB,
//             PSRAM = OPI PSRAM, USB Mode = Hardware CDC and JTAG

#include <Arduino_GFX_Library.h>

// Color names differ between library versions, so define them here (RGB565 values).
#ifndef BLACK
#define BLACK  0x0000
#endif
#ifndef WHITE
#define WHITE  0xFFFF
#endif
#ifndef RED
#define RED    0xF800
#endif
#ifndef GREEN
#define GREEN  0x07E0
#endif
#ifndef BLUE
#define BLUE   0x001F
#endif
#ifndef YELLOW
#define YELLOW 0xFFE0
#endif
#ifndef CYAN
#define CYAN   0x07FF
#endif

// ----- Pins from the Waveshare wiki -----
#define PIN_LCD_MOSI 45
#define PIN_LCD_SCLK 40
#define PIN_LCD_CS   42
#define PIN_LCD_DC   41
#define PIN_LCD_RST  39
#define PIN_LCD_BL   48
#define PIN_BOOT      0     // assumed; the test will show if it is right

// If the screen stays dark, change this to LOW and upload again.
#define BL_ON  HIGH

Arduino_DataBus *bus = new Arduino_ESP32SPI(PIN_LCD_DC, PIN_LCD_CS, PIN_LCD_SCLK, PIN_LCD_MOSI, GFX_NOT_DEFINED);
// rotation 1 = landscape (320x172). The 34 values are the 172-pixel panel offset.
Arduino_GFX *gfx = new Arduino_ST7789(bus, PIN_LCD_RST, 1 /*rotation*/, true /*IPS*/,
                                      172, 320, 34, 0, 34, 0);

uint32_t presses = 0;
bool lastDown = false;

void drawStatic() {
  int w = gfx->width(), h = gfx->height();
  gfx->fillScreen(BLACK);

  // Border: all 4 edges must be visible and not cut off. If one side is missing,
  // the offset is wrong.
  gfx->drawRect(0, 0, w, h, WHITE);
  gfx->drawRect(1, 1, w - 2, h - 2, WHITE);

  // Color bars: left to right must be RED, GREEN, BLUE. Otherwise colors are swapped/inverted.
  int bw = (w - 20) / 3;
  gfx->fillRect(10, 40, bw, 30, RED);
  gfx->fillRect(10 + bw, 40, bw, 30, GREEN);
  gfx->fillRect(10 + 2 * bw, 40, bw, 30, BLUE);

  gfx->setTextColor(YELLOW, BLACK);
  gfx->setTextSize(2);
  gfx->setCursor(10, 10);
  gfx->print("KeyNest HW test");

  gfx->setTextSize(1);
  gfx->setTextColor(WHITE, BLACK);
  gfx->setCursor(10, 80);
  gfx->printf("Size %dx%d  Flash %uMB  PSRAM %uMB", w, h,
              (unsigned)(ESP.getFlashChipSize() / (1024 * 1024)),
              (unsigned)(ESP.getPsramSize() / (1024 * 1024)));
  gfx->setCursor(10, 95);
  gfx->print("Press the BOOT button.");
}

void drawDynamic() {
  gfx->setTextSize(2);
  gfx->setTextColor(GREEN, BLACK);
  gfx->setCursor(10, 115);
  gfx->printf("BOOT: %s   ", digitalRead(PIN_BOOT) == LOW ? "DOWN" : "up  ");
  gfx->setCursor(10, 140);
  gfx->setTextColor(CYAN, BLACK);
  gfx->printf("Presses: %lu   ", (unsigned long)presses);
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, BL_ON);
  pinMode(PIN_BOOT, INPUT_PULLUP);

  if (!gfx->begin()) {
    Serial.println("gfx->begin() failed");
  }
  drawStatic();
  drawDynamic();
  Serial.println("KeyNest hardware test running");
}

void loop() {
  bool down = (digitalRead(PIN_BOOT) == LOW);
  if (down && !lastDown) {
    presses++;
    Serial.printf("BOOT pressed (%lu)\n", (unsigned long)presses);
  }
  lastDown = down;
  drawDynamic();
  delay(30);
}
