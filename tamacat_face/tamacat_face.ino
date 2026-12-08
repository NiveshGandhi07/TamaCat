// TamaCat Face - full-screen cat, tilt-tracking eyes, pomodoro with shake-to-break
// Board: ESP32-C3 SuperMini ("ESP32C3 Dev Module", USB CDC On Boot: Enabled)
//
// Wiring:
//   OLED      : GND->G, VDD->3V3, SCK->GPIO4, SDA->GPIO3
//   MPU-6050  : VCC->3V3, GND->G, SCL->GPIO4, SDA->GPIO3 (shares the OLED's rows)
//   Dial (pot): outer legs -> 3V3 and G, middle leg -> GPIO1
//   Touch pads: A -> GPIO5, B -> GPIO7, C -> GPIO6
//   Speaker   : GPIO0 -> 180 ohm -> speaker +, speaker - -> G
//
// Controls:
//   Dial  : focus length 0, 1, 5, 10 ... 60 min (while no timer is running)
//   A     : feed the cat
//   B     : start focus -> start break -> back to the cat
//   C     : sleep / wake
//   Shake : add 5 minutes to the running timer (focus or break)
//   Tilt  : the eyes follow
//
// Pomodoro flow:
//   IDLE -(B)-> FOCUS counts down (shake = +5 min, also during break). At 0 it keeps counting
//   as overtime (+mm:ss); the cat meows for the first 10 s, then goes quiet.
//   -(B)-> BREAK counts down, same overtime at 0 -(B)-> IDLE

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

// Shake tuning: a shake = SHAKE_PEAKS jolts stronger than SHAKE_G within SHAKE_WINDOW ms.
// Raise SHAKE_G or SHAKE_PEAKS if it triggers by accident; lower them if it's too hard.
const float SHAKE_G = 0.8;
const int SHAKE_PEAKS = 4;
const unsigned long SHAKE_WINDOW = 1200;

Adafruit_SSD1306 d(128, 64, &Wire, -1);

// ---- state ----
enum Phase { IDLE, FOCUS, BREAK };
Phase phase = IDLE;
unsigned long phaseEnd = 0, lastChime = 0;
long phaseTotal = 1;   // seconds, for the progress bar
int focusMin = 25;

bool mpuOk = false;
float tx = 0, ty = 0;
bool sleeping = false;
unsigned long eatUntil = 0, happyUntil = 0, showTimeUntil = 0;
unsigned long nextBlink = 0, blinkEnd = 0;

bool lastPad[3] = {false, false, false};
const int pads[3] = {PAD_A, PAD_B, PAD_C};

// ---- sound ----
void beep(int f, int ms) { tone(SPK, f, ms); delay(ms + 10); }
void soundClick() { beep(2000, 15); }
void soundEat()   { beep(784, 50); beep(659, 50); beep(784, 50); }
void soundHappy() { beep(1319, 70); beep(1568, 70); beep(2093, 110); }
void soundMeow()  { for (int f = 900; f < 1400; f += 50) beep(f, 12); for (int f = 1400; f > 700; f -= 35) beep(f, 12); }
void soundSleep() { beep(784, 120); beep(523, 200); }
void soundChime() { beep(1568, 90); delay(60); beep(1319, 140); }

// A slidier meow: quick rise, hold, long fall. 'pitch' shifts it so they don't all sound the same.
void meow(int base) {
  for (int f = base; f < base * 2; f += base / 12) beep(f, 9);
  beep(base * 2, 40);
  for (int f = base * 2; f > base * 3 / 4; f -= base / 20) beep(f, 9);
}
int meowCount = 0;
void soundAlarmMeow(int n) {
  const int bases[] = {700, 820, 640, 760};
  meow(bases[n % 4]);
  if (n % 3 == 2) { delay(80); meow(900); }   // sometimes a double "mew-mew"
}

// ---- tilt / shake sensor ----
bool mpuInit() {
  Wire.beginTransmission(MPU);
  Wire.write(0x6B); Wire.write(0);
  return Wire.endTransmission() == 0;
}

bool readAccel(float &ax, float &ay, float &az) {
  Wire.beginTransmission(MPU);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU, (uint8_t)6) != 6) return false;
  int16_t v[3];
  for (int i = 0; i < 3; i++) {
    int16_t hi = Wire.read();
    int16_t lo = Wire.read();
    v[i] = (int16_t)((hi << 8) | lo);
  }
  ax = v[0] / 16384.0; ay = v[1] / 16384.0; az = v[2] / 16384.0;
  return true;
}

// Counts sharp jolts. Tilting keeps total force near 1 g, so it never counts.
unsigned long peakTimes[8];
int peakCount = 0;
bool aboveLast = false;
unsigned long shakeCooldown = 0;

bool detectShake(float ax, float ay, float az, unsigned long now) {
  float jolt = fabs(sqrtf(ax * ax + ay * ay + az * az) - 1.0f);
  bool above = jolt > SHAKE_G;
  bool fired = false;
  if (above && !aboveLast && now > shakeCooldown) {
    // drop peaks older than the window
    int k = 0;
    for (int i = 0; i < peakCount; i++)
      if (now - peakTimes[i] <= SHAKE_WINDOW) peakTimes[k++] = peakTimes[i];
    peakCount = k;
    if (peakCount < 8) peakTimes[peakCount++] = now;
    if (peakCount >= SHAKE_PEAKS) {
      fired = true;
      peakCount = 0;
      shakeCooldown = now + 1500;     // ignore shaking for a moment after
    }
  }
  aboveLast = above;
  return fired;
}

// ---- dial: 0, 1, 5, 10 ... 60 minutes ----
int dialRaw = -1000;
bool readDialMinutes(int &minutes) {
  int v = analogRead(DIAL);
  if (abs(v - dialRaw) < 50) return false;
  dialRaw = v;
  // 14 positions: 0, 1, 5, 10, 15 ... 60
  int idx = constrain((v * 13L + 2047) / 4095, 0, 13);
  minutes = (idx == 0) ? 0 : (idx == 1) ? 1 : (idx - 1) * 5;
  return true;
}

// ---- big cat face ----
void drawEar(bool left) {
  int s = left ? 1 : -1, o = left ? 0 : 128;
  int x0 = o + s * 8, x1 = o + s * 16, x2 = o + s * 46;
  d.fillTriangle(x0, 28, x1, 0, x2, 14, SSD1306_WHITE);
  d.fillTriangle(o + s * 13, 24, o + s * 17, 6, o + s * 37, 16, SSD1306_BLACK);
  // ear fur tufts
  d.drawLine(o + s * 17, 10, o + s * 21, 17, SSD1306_WHITE);
  d.drawLine(o + s * 20, 9, o + s * 24, 16, SSD1306_WHITE);
}

void drawEye(int cx, int cy, bool blink, bool happy) {
  if (sleeping) {
    for (int i = -9; i <= 9; i++) {
      d.drawPixel(cx + i, cy + 2 - (i * i) / 30, SSD1306_WHITE);
      d.drawPixel(cx + i, cy + 3 - (i * i) / 30, SSD1306_WHITE);
    }
    d.drawLine(cx + 8, cy + 1, cx + 11, cy - 1, SSD1306_WHITE);   // lashes
    d.drawLine(cx - 8, cy + 1, cx - 11, cy - 1, SSD1306_WHITE);
    return;
  }
  if (happy) {
    for (int t = 0; t < 2; t++) {
      d.drawLine(cx - 9, cy + 3 + t, cx, cy - 5 + t, SSD1306_WHITE);
      d.drawLine(cx, cy - 5 + t, cx + 9, cy + 3 + t, SSD1306_WHITE);
    }
    return;
  }
  if (blink) { d.fillRect(cx - 11, cy, 22, 3, SSD1306_WHITE); return; }

  d.fillCircle(cx, cy, 13, SSD1306_WHITE);
  int px = cx + (int)(tx * 7), py = cy + (int)(ty * 5);
  d.fillCircle(px, py, 7, SSD1306_BLACK);
  d.fillCircle(px + 3, py - 3, 2, SSD1306_WHITE);     // big shine
  d.drawPixel(px - 3, py + 3, SSD1306_WHITE);         // small shine
  // upper lid line
  d.drawFastHLine(cx - 9, cy - 13, 18, SSD1306_BLACK);
}

void drawFace(unsigned long now) {
  d.clearDisplay();
  drawEar(true);
  drawEar(false);

  // head
  d.fillRoundRect(2, 12, 124, 60, 26, SSD1306_BLACK);
  d.drawRoundRect(2, 12, 124, 60, 26, SSD1306_WHITE);

  // cheek fluff (little zig-zags on the sides)
  for (int i = 0; i < 3; i++) {
    int y = 40 + i * 5;
    d.drawLine(2, y, 0, y + 2, SSD1306_WHITE);
    d.drawLine(125, y, 127, y + 2, SSD1306_WHITE);
  }

  // forehead tabby stripes
  d.drawLine(58, 14, 59, 20, SSD1306_WHITE);
  d.drawLine(64, 13, 64, 21, SSD1306_WHITE);
  d.drawLine(70, 14, 69, 20, SSD1306_WHITE);
  // side stripes
  d.drawLine(6, 30, 12, 31, SSD1306_WHITE);
  d.drawLine(6, 34, 11, 35, SSD1306_WHITE);
  d.drawLine(122, 30, 116, 31, SSD1306_WHITE);
  d.drawLine(122, 34, 117, 35, SSD1306_WHITE);

  bool blink = now < blinkEnd, happy = now < happyUntil;
  drawEye(40, 34, blink, happy);
  drawEye(88, 34, blink, happy);

  // blush (dotted)
  for (int x = 0; x < 8; x += 2) for (int y = 0; y < 3; y += 2) {
    d.drawPixel(24 + x + (y % 4) / 2, 48 + y, SSD1306_WHITE);
    d.drawPixel(97 + x + (y % 4) / 2, 48 + y, SSD1306_WHITE);
  }

  // nose
  d.fillTriangle(60, 45, 68, 45, 64, 49, SSD1306_WHITE);
  d.drawPixel(62, 46, SSD1306_BLACK);

  // mouth
  if (now < eatUntil) {
    int r = ((now / 150) % 2) ? 5 : 3;
    d.fillCircle(64, 56, r, SSD1306_WHITE);
    d.fillCircle(64, 56, r - 1, SSD1306_BLACK);
    d.fillRect(62, 56 + r - 3, 5, 2, SSD1306_WHITE);   // tongue
  } else {
    d.drawLine(64, 49, 64, 52, SSD1306_WHITE);
    d.drawLine(64, 52, 61, 55, SSD1306_WHITE);
    d.drawLine(61, 55, 58, 53, SSD1306_WHITE);
    d.drawLine(64, 52, 67, 55, SSD1306_WHITE);
    d.drawLine(67, 55, 70, 53, SSD1306_WHITE);
    d.drawPixel(62, 57, SSD1306_WHITE);                  // little fangs
    d.drawPixel(66, 57, SSD1306_WHITE);
  }

  // whiskers with dots
  d.drawLine(22, 46, 2, 42, SSD1306_WHITE);
  d.drawLine(22, 50, 1, 50, SSD1306_WHITE);
  d.drawLine(22, 54, 3, 58, SSD1306_WHITE);
  d.drawLine(106, 46, 126, 42, SSD1306_WHITE);
  d.drawLine(106, 50, 127, 50, SSD1306_WHITE);
  d.drawLine(106, 54, 125, 58, SSD1306_WHITE);
  d.drawPixel(52, 47, SSD1306_WHITE); d.drawPixel(54, 50, SSD1306_WHITE);
  d.drawPixel(76, 47, SSD1306_WHITE); d.drawPixel(74, 50, SSD1306_WHITE);

  if (sleeping) {
    d.setTextColor(SSD1306_WHITE);
    d.setTextSize(1);
    int bob = (now / 500) % 2;
    d.setCursor(96, 19 - bob); d.print("z");
    d.setCursor(103, 14 + bob); d.print("Z");
  }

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

// ---- small cat for the timer screen ----
void drawSmallCat(int x, int y, bool awake, unsigned long now) {
  // tail curled around the front
  d.drawCircleHelper(x + 20, y + 26, 16, 0x4 | 0x8, SSD1306_WHITE);
  d.drawCircleHelper(x + 20, y + 26, 15, 0x8, SSD1306_WHITE);
  // body
  d.fillRoundRect(x + 4, y + 12, 34, 19, 9, SSD1306_BLACK);
  d.drawRoundRect(x + 4, y + 12, 34, 19, 9, SSD1306_WHITE);
  for (int i = 0; i < 3; i++)                               // back stripes
    d.drawLine(x + 11 + i * 6, y + 13, x + 13 + i * 6, y + 17, SSD1306_WHITE);
  // front paws
  d.drawRoundRect(x + 26, y + 27, 6, 4, 2, SSD1306_WHITE);
  d.drawRoundRect(x + 33, y + 27, 6, 4, 2, SSD1306_WHITE);
  // ears + head
  d.fillTriangle(x + 25, y + 11, x + 27, y + 1, x + 34, y + 7, SSD1306_WHITE);
  d.fillTriangle(x + 36, y + 7, x + 43, y + 1, x + 45, y + 11, SSD1306_WHITE);
  d.fillCircle(x + 35, y + 15, 10, SSD1306_BLACK);
  d.drawCircle(x + 35, y + 15, 10, SSD1306_WHITE);
  d.drawLine(x + 35, y + 6, x + 35, y + 8, SSD1306_WHITE);  // forehead stripe
  // face
  if (awake) {
    d.fillCircle(x + 31, y + 14, 2, SSD1306_WHITE);
    d.fillCircle(x + 39, y + 14, 2, SSD1306_WHITE);
    d.drawPixel(x + 31, y + 13, SSD1306_BLACK);
    d.drawPixel(x + 39, y + 13, SSD1306_BLACK);
  } else {
    d.drawLine(x + 29, y + 15, x + 32, y + 16, SSD1306_WHITE);
    d.drawLine(x + 38, y + 16, x + 41, y + 15, SSD1306_WHITE);
  }
  d.drawPixel(x + 35, y + 18, SSD1306_WHITE);
  d.drawPixel(x + 34, y + 20, SSD1306_WHITE);
  d.drawPixel(x + 36, y + 20, SSD1306_WHITE);
  d.drawLine(x + 25, y + 18, x + 20, y + 17, SSD1306_WHITE); // whiskers
  d.drawLine(x + 45, y + 18, x + 50, y + 17, SSD1306_WHITE);
  if (!awake) {
    d.setTextSize(1);
    d.setTextColor(SSD1306_WHITE);
    int t = (now / 600) % 3;
    d.setCursor(x + 46, y + 2 - t); d.print("z");
    if (t > 0) { d.setCursor(x + 52, y - 4 - t); d.print("z"); }
  }
}

void drawTimerScreen(unsigned long now) {
  d.clearDisplay();
  long total = phaseTotal;
  long left = (long)(phaseEnd - now) / 1000;
  bool over = (long)(now - phaseEnd) >= 0;

  char buf[10];
  d.setTextSize(3);
  d.setTextColor(SSD1306_WHITE);
  if (!over) {
    snprintf(buf, sizeof(buf), "%02ld:%02ld", left / 60, left % 60);
    d.setCursor(19, 2);
  } else {
    long extra = (long)(now - phaseEnd) / 1000;
    snprintf(buf, sizeof(buf), "+%02ld:%02ld", (extra / 60) % 100, extra % 60);
    d.setCursor(10, 2);
  }
  d.print(buf);

  int w = over ? 124 : (int)constrain(124L * (total - left) / max(total, 1L), 0L, 124L);
  d.drawRect(2, 28, 124, 5, SSD1306_WHITE);
  d.fillRect(2, 28, w, 5, SSD1306_WHITE);

  d.setTextSize(2);
  d.setCursor(2, 42);
  if (!over || (now / 500) % 2) d.print(phase == BREAK ? "BREAK" : "FOCUS");   // label blinks in overtime

  // cat naps during focus, wakes for break and when time's up
  drawSmallCat(68, 32, phase == BREAK || over, now);
  d.display();
}

// ---- phase changes ----
void startFocus(unsigned long now) {
  phase = FOCUS; phaseEnd = now + focusMin * 60000UL; lastChime = 0; meowCount = 0;
  phaseTotal = focusMin * 60L;
  soundHappy();
}
void startBreak(unsigned long now) {
  phase = BREAK; phaseEnd = now + BREAK_MIN * 60000UL; lastChime = 0; meowCount = 0;
  phaseTotal = BREAK_MIN * 60L;
  happyUntil = now + 2000;
  soundMeow();
}
void endAll(unsigned long now) {
  phase = IDLE; sleeping = false; happyUntil = now + 2000;
  soundHappy();
}
void addFive(unsigned long now) {          // shake: +5 min to focus or break
  if ((long)(now - phaseEnd) >= 0) {             // in overtime: 5 more minutes from now
    phaseEnd = now; phaseTotal = 0;
  }
  phaseEnd += 5 * 60000UL;
  phaseTotal += 300;
  lastChime = 0; meowCount = 0;
  beep(1319, 60); beep(1760, 90);
}

void advance(unsigned long now) {          // B
  if (phase == FOCUS) startBreak(now);
  else if (phase == BREAK) endAll(now);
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
  Serial.println(mpuOk ? "MPU-6050 OK" : "MPU-6050 not found");

  readDialMinutes(focusMin);
  nextBlink = millis() + 2500;
  soundMeow();
}

void loop() {
  unsigned long now = millis();

  bool hit[3];
  for (int i = 0; i < 3; i++) {
    bool v = digitalRead(pads[i]);
    hit[i] = v && !lastPad[i];
    lastPad[i] = v;
  }

  float ax = 0, ay = 0, az = 1;
  bool haveAccel = mpuOk && readAccel(ax, ay, az);
  bool shaken = haveAccel && detectShake(ax, ay, az, now);
  if (shaken) Serial.println("shake!");

  // B / shake
  if (hit[1]) {
    if (phase == IDLE) {
      if (focusMin == 0) { showTimeUntil = now + 1500; soundSleep(); }
      else startFocus(now);
    } else advance(now);
  }
  if (shaken && phase != IDLE) addFive(now);

  // A / C only on the cat screen
  if (phase == IDLE) {
    if (hit[2]) {
      sleeping = !sleeping;
      if (sleeping) soundSleep(); else { happyUntil = now + 1500; soundHappy(); }
    }
    if (hit[0] && !sleeping) { eatUntil = now + 2500; soundEat(); }

    int m;
    if (readDialMinutes(m) && m != focusMin) { focusMin = m; showTimeUntil = now + 2000; soundClick(); }
  }

  // time's up: meow every ~1.5 s for 10 s, then quiet (overtime keeps counting)
  if (phase != IDLE && (long)(now - phaseEnd) >= 0 && now - phaseEnd < 10000) {
    if (lastChime == 0 || now - lastChime > 1500) {
      soundAlarmMeow(meowCount++);
      lastChime = millis();
    }
  }

  // eyes follow tilt
  if (haveAccel) {
    float targetX = constrain(ax * TILT_SIGN_X * 1.5f, -1.0f, 1.0f);
    float targetY = constrain(ay * TILT_SIGN_Y * 1.5f, -1.0f, 1.0f);
    tx += (targetX - tx) * 0.25f;
    ty += (targetY - ty) * 0.25f;
  }

  if (now > nextBlink) {
    blinkEnd = now + 140;
    nextBlink = now + 2500 + random(0, 3000);
  }

  if (phase == IDLE) drawFace(now); else drawTimerScreen(now);
  delay(15);
}