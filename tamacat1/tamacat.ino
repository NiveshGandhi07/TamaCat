// TamaCat - a tiny Tamagotchi-style pet for Arduino UNO R4 WiFi
// Screen: 0.96" 128x64 I2C OLED (SSD1306), pins GND VDD SCK SDA
// Libraries (Library Manager): "Adafruit SSD1306" + "Adafruit GFX Library"
//
// Wiring:
//   OLED GND -> GND        OLED VDD -> 3.3V (5V also works on most modules)
//   OLED SCK -> SCL        OLED SDA -> SDA   (the two pins next to AREF; A5/A4 also work)
//   Button A (next)  -> D2 and GND
//   Button B (select)-> D3 and GND
//   Button C (back / wake) -> D4 and GND
//   No resistors needed; the code uses the internal pull-ups.

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "cat_bitmaps.h"

Adafruit_SSD1306 display(128, 64, &Wire, -1);

const int BTN_A = 2, BTN_B = 3, BTN_C = 4;
const int pins[3] = {BTN_A, BTN_B, BTN_C};
bool lastState[3] = {HIGH, HIGH, HIGH};

int food = 80, fun = 80, energy = 80;   // 0..100
bool sleeping = false;
int menu = 0;
const char* menuItems[] = {"Feed", "Play", "Sleep"};
const int MENU_COUNT = 3;

unsigned long lastDecay = 0, lastBlink = 0, msgUntil = 0;
bool blinking = false;
const char* message = "";

const unsigned long DECAY_MS = 10000;   // stats drop every 10 s

bool pressed(int i) {
  bool now = digitalRead(pins[i]);
  bool hit = (lastState[i] == HIGH && now == LOW);
  lastState[i] = now;
  return hit;
}

void say(const char* m) { message = m; msgUntil = millis() + 1500; }

void bar(int y, const char* label, int v) {
  display.setCursor(54, y);
  display.print(label);
  display.drawRect(84, y, 42, 8, SSD1306_WHITE);
  display.fillRect(86, y + 2, map(constrain(v, 0, 100), 0, 100, 0, 38), 4, SSD1306_WHITE);
}

void draw() {
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);

  const unsigned char* frame = sleeping ? cat_sleep : (blinking ? cat_blink : cat_open);
  display.drawBitmap(0, 10, frame, CAT_W, CAT_H, SSD1306_WHITE);

  if (sleeping) {
    display.setCursor(40, 2);
    display.print((millis() / 500) % 2 ? "z Z" : "Z z");
  }

  bar(12, "FOOD", food);
  bar(24, "FUN", fun);
  bar(36, "ZZZ", energy);

  display.setCursor(56, 54);
  if (millis() < msgUntil) {
    display.print(message);
  } else if (sleeping) {
    display.print("C = wake");
  } else {
    display.print("< ");
    display.print(menuItems[menu]);
    display.print(" >");
  }
  display.display();
}

void setup() {
  for (int i = 0; i < 3; i++) pinMode(pins[i], INPUT_PULLUP);
  Wire.begin();
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {   // try 0x3D if the screen stays blank
    while (true) {}
  }
  display.clearDisplay();
  display.display();
  say("Hi! Meow!");
}

void loop() {
  unsigned long now = millis();

  // Buttons
  bool a = pressed(0), b = pressed(1), c = pressed(2);
  if (sleeping) {
    if (c) { sleeping = false; say("Good morning"); }
  } else {
    if (a) menu = (menu + 1) % MENU_COUNT;
    if (c) menu = (menu + MENU_COUNT - 1) % MENU_COUNT;
    if (b) {
      if (menu == 0) {
        if (food >= 100) say("I'm full!");
        else { food = min(100, food + 25); say("Nom nom!"); }
      } else if (menu == 1) {
        if (energy < 15) say("Too tired..");
        else { fun = min(100, fun + 25); energy -= 10; food = max(0, food - 5); say("Purrr!"); }
      } else {
        sleeping = true;
      }
    }
  }

  // Stats over time
  if (now - lastDecay > DECAY_MS) {
    lastDecay = now;
    food = max(0, food - 3);
    fun = max(0, fun - 2);
    if (sleeping) {
      energy = min(100, energy + 8);
      if (energy >= 100) { sleeping = false; say("Rested!"); }
    } else {
      energy = max(0, energy - 2);
    }
    if (!sleeping && food < 20) say("Hungry!");
    else if (!sleeping && fun < 20) say("Bored...");
  }

  // Blink every few seconds
  if (!blinking && now - lastBlink > 3000) { blinking = true; lastBlink = now; }
  if (blinking && now - lastBlink > 150) blinking = false;

  draw();
  delay(20);
}
