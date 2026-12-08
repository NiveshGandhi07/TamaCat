// TamaCat Face - full-screen cat with tilt-tracking eyes + pomodoro dial
// Board: ESP32-C3 SuperMini ("ESP32C3 Dev Module", USB CDC On Boot: Enabled)
//
// Wiring (same as before, plus MPU-6050 and the dial):
//   OLED      : GND->G, VDD->3V3, SCK->GPIO4, SDA->GPIO3
//   MPU-6050  : VCC->3V3, GND->G, SCL->GPIO4, SDA->GPIO3 (shares the OLED's rows), AD0 and INT empty
//   Dial (pot): outer legs -> 3V3 and G, middle leg -> GPIO1
//   Touch pads: A (feed) -> GPIO5, B (timer) -> GPIO7, C (sleep/wake) -> GPIO6
//   Speaker   : GPIO0 -> 180 ohm -> speaker +, speaker - -> G
//
// Controls:
//   Turn the dial : set focus time, 0-60 min in 1-min steps (when the timer is not running)
//   A             : feed the cat
//   B             : start the timer / stop it
//   C             : sleep / wake
//   Tilt sideways : the eyes follow

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

const int SDA_PIN = 3, SCL_PIN = 4;
const int PAD_A = 5, PAD_B = 7, PAD_C = 6;
const int SPK = 0, DIAL = 1;
const int MPU = 0x68;

// If the eyes move the wrong way, change 1 to -1
const int TILT_SIGN_X = 1;
const int TILT_SIGN_Y = 1;

const int BREAK_MIN = 5;

Adafruit_SSD1306 d(128, 64, &Wire, -1);

// ---- state ----
bool mpuOk = false;
float tx = 0, ty = 0;                 // smoothed tilt, -1..1
bool sleeping = false;
unsigned long eatUntil = 0, happyUntil = 0;
unsigned long nextBlink = 0, blinkEnd = 0;

int focusMin = 25;
bool running = false, onBreak = false;
unsigned long endAt = 0, showTimeUntil = 0;

bool lastPad[3] = {false, false, false};
const int pads[3] = {PAD_A, PAD_B, PAD_C};

// ---- sound ----
void beep(int f, int ms) { tone(SPK, f, ms); delay(ms + 10); }
void soundClick() { beep(2000, 15); }
void soundEat()   { beep(784, 50); beep(659, 50); beep(784, 50); }
void soundHappy() { beep(1319, 70); beep(1568, 70); beep(2093, 110); }
void soundMeow()  { for (int f = 900; f < 1400; f += 50) beep(f, 12); for (int f = 1400; f > 700; f -= 35) beep(f, 12); }
void soundSleep() { beep(784, 120); beep(523, 200); }
void soundDone()  { for (int i = 0; i < 3; i++) { beep(1568, 120); delay(80); } soundMeow(); }

// ---- tilt sensor ----
bool mpuInit() {
  Wire.beginTransmission(MPU);
  Wire.write(0x6B); Wire.write(0);   // wake up
  return Wire.endTransmission() == 0;
}

bool readAccel(float &ax, float &ay) {
  Wire.beginTransmission(MPU);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU, (uint8_t)4) != 4) return false;
  int16_t xh = Wire.read(); int16_t xl = Wire.read();
  int16_t yh = Wire.read(); int16_t yl = Wire.read();
  ax = (int16_t)((xh << 8) | xl) / 16384.0;
  ay = (int16_t)((yh << 8) | yl) / 16384.0;
  return true;
}

// ---- dial: 0..60 minutes in 1-minute steps ----
int dialRaw = -1000;
bool readDialMinutes(int &minutes) {
  int v = analogRead(DIAL);                    // 0..4095
  if (abs(v - dialRaw) < 50) return false;     // ignore jitter
  dialRaw = v;
  minutes = constrain((v * 60L + 2047) / 4095, 0, 60);
  return true;
}

// ---- small napping cat for the timer screen ----
void drawNapCat(int x, int y, bool awake, unsigned long now) {
  // tail
  d.drawCircleHelper(x + 4, y + 18, 8, 0x8, SSD1306_WHITE);
  // body (loaf)
  d.fillRoundRect(x + 4, y + 12, 34, 20, 10, SSD1306_BLACK);
  d.drawRoundRect(x + 4, y + 12, 34, 20, 10, SSD1306_WHITE);
  // ears
  d.fillTriangle(x + 25, y + 10, x + 28, y + 1, x + 33, y + 8, SSD1306_WHITE);
  d.fillTriangle(x + 37, y + 8, x + 42, y + 1, x + 44, y + 11, SSD1306_WHITE);
  // head
  d.fillCircle(x + 35, y + 15, 10, SSD1306_BLACK);
  d.drawCircle(x + 35, y + 15, 10, SSD1306_WHITE);
  // eyes
  if (awake) {
    d.fillCircle(x + 31, y + 14, 2, SSD1306_WHITE);
    d.fillCircle(x + 39, y + 14, 2, SSD1306_WHITE);
  } else {
    d.drawLine(x + 29, y + 15, x + 33, y + 15, SSD1306_WHITE);
    d.drawLine(x + 37, y + 15, x + 41, y + 15, SSD1306_WHITE);
  }
  d.drawPixel(x + 35, y + 18, SSD1306_WHITE);   // nose
  // paws
  d.drawLine(x + 12, y + 31, x + 16, y + 31, SSD1306_BLACK);
  d.drawPixel(x + 14, y + 30, SSD1306_WHITE);
  // floating z's
  if (!awake) {
    d.setTextSize(1);
    d.setTextColor(SSD1306_WHITE);
    int t = (now / 600) % 3;
    d.setCursor(x + 44, y + 2 - t);     d.print("z");
    if (t > 0) { d.setCursor(x + 50, y - 4 - t); d.print("z"); }
  }
}

void drawTimerScreen(unsigned long now) {
  d.clearDisplay();
  long total = (onBreak ? BREAK_MIN : focusMin) * 60L;
  long secs = (long)(endAt - now) / 1000;
  if (secs < 0) secs = 0;

  // big timer up top
  char buf[8];
  snprintf(buf, sizeof(buf), "%02ld:%02ld", secs / 60, secs % 60);
  d.setTextSize(3);
  d.setTextColor(SSD1306_WHITE);
  d.setCursor(19, 2);
  d.print(buf);

  // progress bar
  int w = total > 0 ? (int)(124L * (total - secs) / total) : 0;
  d.drawRect(2, 28, 124, 5, SSD1306_WHITE);
  d.fillRect(2, 28, w, 5, SSD1306_WHITE);

  // label + napping cat
  d.setTextSize(1);
  d.setCursor(2, 44);
  d.print(onBreak ? "BREAK" : "FOCUS");
  drawNapCat(64, 32, onBreak, now);

  d.display();
}

// ---- drawing ----
void drawEar(int x0, int y0, int x1, int y1, int x2, int y2) {
  d.fillTriangle(x0, y0, x1, y1, x2, y2, SSD1306_WHITE);
  int cx = (x0 + x1 + x2) / 3, cy = (y0 + y1 + y2) / 3;
  d.fillTriangle((x0 + cx) / 2, (y0 + cy) / 2 + 2, (x1 + cx) / 2, (y1 + cy) / 2 + 2,
                 (x2 + cx) / 2, (y2 + cy) / 2 + 2, SSD1306_BLACK);
}

void drawEye(int cx, int cy, bool blink, bool happy) {
  if (sleeping) {                       // closed, curved down
    for (int i = -9; i <= 9; i++) d.drawPixel(cx + i, cy + 2 - (i * i) / 30, SSD1306_WHITE);
    for (int i = -9; i <= 9; i++) d.drawPixel(cx + i, cy + 3 - (i * i) / 30, SSD1306_WHITE);
    return;
  }
  if (happy) {                          // ^ ^
    d.drawLine(cx - 9, cy + 3, cx, cy - 5, SSD1306_WHITE);
    d.drawLine(cx, cy - 5, cx + 9, cy + 3, SSD1306_WHITE);
    d.drawLine(cx - 9, cy + 4, cx, cy - 4, SSD1306_WHITE);
    d.drawLine(cx, cy - 4, cx + 9, cy + 4, SSD1306_WHITE);
    return;
  }
  if (blink) { d.fillRect(cx - 11, cy, 22, 3, SSD1306_WHITE); return; }

  d.fillCircle(cx, cy, 13, SSD1306_WHITE);
  int px = cx + (int)(tx * 7), py = cy + (int)(ty * 5);
  d.fillCircle(px, py, 6, SSD1306_BLACK);
  d.fillCircle(px + 2, py - 2, 2, SSD1306_WHITE);   // shine
}

void drawCat(unsigned long now) {
  d.clearDisplay();

  // ears, then head over their bases
  drawEar(8, 26, 16, 0, 44, 14);
  drawEar(120, 26, 112, 0, 84, 14);
  d.fillRoundRect(2, 12, 124, 60, 26, SSD1306_BLACK);
  d.drawRoundRect(2, 12, 124, 60, 26, SSD1306_WHITE);

  // forehead stripes
  d.drawLine(58, 14, 58, 19, SSD1306_WHITE);
  d.drawLine(64, 13, 64, 20, SSD1306_WHITE);
  d.drawLine(70, 14, 70, 19, SSD1306_WHITE);

  bool blink = now < blinkEnd;
  bool happy = now < happyUntil;
  drawEye(40, 34, blink, happy);
  drawEye(88, 34, blink, happy);

  // nose
  d.fillTriangle(61, 46, 67, 46, 64, 49, SSD1306_WHITE);

  // mouth
  if (now < eatUntil) {
    int r = ((now / 150) % 2) ? 4 : 2;  // chewing
    d.fillCircle(64, 55, r, SSD1306_WHITE);
    d.fillCircle(64, 55, r - 1, SSD1306_BLACK);
  } else {
    d.drawLine(64, 49, 64, 51, SSD1306_WHITE);
    d.drawLine(64, 51, 60, 54, SSD1306_WHITE);
    d.drawLine(64, 51, 68, 54, SSD1306_WHITE);
  }

  // whiskers
  d.drawLine(22, 47, 2, 44, SSD1306_WHITE);
  d.drawLine(22, 51, 2, 53, SSD1306_WHITE);
  d.drawLine(106, 47, 126, 44, SSD1306_WHITE);
  d.drawLine(106, 51, 126, 53, SSD1306_WHITE);

  // Zzz while sleeping
  if (sleeping) {
    d.setTextColor(SSD1306_WHITE);
    d.setTextSize(1);
    int bob = (now / 500) % 2;
    d.setCursor(98, 18 - bob); d.print("z");
    d.setCursor(104, 13 + bob); d.print("Z");
  }

  // while turning the dial: show the chosen minutes between the ears
  if (now < showTimeUntil) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:00", focusMin);
    d.setTextSize(1);
    d.setTextColor(SSD1306_WHITE);
    d.setCursor(49, 2);
    d.print(buf);
  }

  d.display();
}

// ---- setup / loop ----
void setup() {
  Serial.begin(115200);
  for (int i = 0; i < 3; i++) pinMode(pads[i], INPUT);
  pinMode(SPK, OUTPUT);
  analogReadResolution(12);

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  if (!d.begin(SSD1306_SWITCHCAPVCC, 0x3C)) d.begin(SSD1306_SWITCHCAPVCC, 0x3D);

  mpuOk = mpuInit();
  Serial.println(mpuOk ? "MPU-6050 OK" : "MPU-6050 not found (eyes will stay centred)");

  readDialMinutes(focusMin);
  nextBlink = millis() + 2500;
  soundMeow();
}

void loop() {
  unsigned long now = millis();

  // touch pads (HIGH when touched)
  bool hit[3];
  for (int i = 0; i < 3; i++) {
    bool v = digitalRead(pads[i]);
    hit[i] = v && !lastPad[i];
    lastPad[i] = v;
  }

  if (hit[2]) {                                   // C: sleep / wake
    sleeping = !sleeping;
    if (sleeping) soundSleep(); else { happyUntil = now + 1500; soundHappy(); }
  }
  if (hit[0] && !sleeping) {                      // A: feed
    eatUntil = now + 2500;
    soundEat();
  }
  if (hit[1]) {                                   // B: start / stop timer
    if (running) { running = false; onBreak = false; soundClick(); }
    else if (focusMin == 0) { showTimeUntil = now + 1500; soundSleep(); }   // dial at 0: nothing to time
    else {
      running = true; onBreak = false;
      endAt = now + focusMin * 60000UL;
      soundHappy();
    }
  }

  // dial (only while the timer is stopped)
  if (!running) {
    int m;
    if (readDialMinutes(m) && m != focusMin) { focusMin = m; showTimeUntil = now + 2000; soundClick(); }
  }

  // timer finished
  if (running && (long)(now - endAt) >= 0) {
    sleeping = false;
    happyUntil = now + 4000;
    soundDone();
    if (!onBreak) { onBreak = true; endAt = millis() + BREAK_MIN * 60000UL; }
    else { running = false; onBreak = false; }
  }

  // tilt -> eyes
  float ax, ay;
  if (mpuOk && readAccel(ax, ay)) {
    float targetX = constrain(ax * TILT_SIGN_X * 1.5f, -1.0f, 1.0f);
    float targetY = constrain(ay * TILT_SIGN_Y * 1.5f, -1.0f, 1.0f);
    tx += (targetX - tx) * 0.25f;
    ty += (targetY - ty) * 0.25f;
  }

  // blinking
  if (now > nextBlink) {
    blinkEnd = now + 140;
    nextBlink = now + 2500 + random(0, 3000);
  }

  if (running) drawTimerScreen(now); else drawCat(now);
  delay(15);
}
