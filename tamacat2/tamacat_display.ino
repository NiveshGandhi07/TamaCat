// TamaCat (display only) - Arduino UNO R4 WiFi + 0.96" 128x64 I2C OLED
// Libraries: "Adafruit SSD1306" + "Adafruit GFX Library"
// Wiring: GND->GND, VDD->3.3V, SCK->SCL, SDA->SDA
// The cat blinks, wanders a little, and naps every so often. No buttons needed.

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "cat_bitmaps.h"

Adafruit_SSD1306 display(128, 64, &Wire, -1);

int x = 40, dir = 1;
bool sleeping = false;
unsigned long lastBlink = 0, lastMove = 0, stateStart = 0;
bool blinking = false;

void setup() {
  Wire.begin();
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {   // try 0x3D if blank
    while (true) {}
  }
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
}

void loop() {
  unsigned long now = millis();

  // Awake for 20 s, then nap for 8 s
  if (!sleeping && now - stateStart > 20000) { sleeping = true;  stateStart = now; }
  if (sleeping  && now - stateStart > 8000)  { sleeping = false; stateStart = now; }

  // Blink every 3 s
  if (!blinking && now - lastBlink > 3000) { blinking = true; lastBlink = now; }
  if (blinking && now - lastBlink > 150) blinking = false;

  // Wander left and right while awake
  if (!sleeping && now - lastMove > 120) {
    lastMove = now;
    x += dir;
    if (x <= 0 || x >= 128 - CAT_W) dir = -dir;
  }

  display.clearDisplay();
  const unsigned char* frame = sleeping ? cat_sleep : (blinking ? cat_blink : cat_open);
  display.drawBitmap(x, 14, frame, CAT_W, CAT_H, SSD1306_WHITE);

  display.setCursor(0, 0);
  if (sleeping) {
    display.print("napping...");
    display.setCursor(x + CAT_W - 4, 6);
    display.print((now / 500) % 2 ? "z" : "Z");
  } else {
    display.print("TamaCat :3");
  }

  display.display();
  delay(20);
}
