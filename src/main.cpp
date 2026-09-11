#include <Arduino.h>
#include <Wire.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

static const int PIN_SDA = 21;
static const int PIN_SCL = 22;
static const int PIN_CLK = 32;  // rotA
static const int PIN_DT  = 33;  // rotB
static const int PIN_BTN = 23;

static const int SCREEN_WIDTH  = 128;
static const int SCREEN_HEIGHT = 64;
static const int OLED_RESET    = -1;
static const uint8_t OLED_ADDR = 0x3C;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
Preferences prefs;

enum Mode { MODE_PLAY, MODE_MENU, MODE_EDIT };
Mode mode = MODE_PLAY;

int value = 0;
static const int VALUE_MIN = 0;
static const int VALUE_MAX = 127;

struct Feel {
  uint16_t stableUs;       // Kontakt muss so lange ruhig sein
  uint16_t lockoutMs;      // Pause nach einem Klick
  uint8_t  stepsPerClick;  // 1, 2 oder 4 Gray-Schritte = 1 Klick
  uint8_t  invert;
  uint8_t  accelOn;
  uint16_t accelFastMs;
  uint16_t accelMedMs;
  uint8_t  accelFastMul;
  uint8_t  accelMedMul;
};

Feel feel = {1200, 8, 4, 0, 0, 80, 160, 4, 2};

static const uint32_t OLED_MIN_REFRESH_MS = 25;
static const uint32_t BTN_DEBOUNCE_MS     = 30;
static const uint32_t BTN_LONG_MS         = 700;

enum ParamId {
  P_STABLE, P_LOCK, P_STEPS, P_INVERT, P_ACCEL,
  P_FAST_MS, P_MED_MS, P_FAST_MUL, P_MED_MUL,
  P_COUNT
};

static const char* PARAM_NAME[P_COUNT] = {
  "Stable us",
  "Lockout ms",
  "Gray/Klick",
  "Invert",
  "Accel an",
  "Accel schnell",
  "Accel mittel",
  "Accel x schnell",
  "Accel x mittel"
};

int menuIndex = 0;
bool dirty = true;
uint32_t lastDraw = 0;
uint32_t lastDetentMs = 0;

static const int8_t ENC_TABLE[16] = {
  0, -1,  1,  0,
  1,  0,  0, -1,
 -1,  0,  0,  1,
  0,  1, -1,  0
};

uint8_t  rawAB = 0;
uint8_t  stableAB = 0;
uint32_t rawSinceUs = 0;
int8_t   cycleAccum = 0;
uint32_t lockUntilMs = 0;

static int clampi(int v, int lo, int hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static int paramGet(int id) {
  switch (id) {
    case P_STABLE:    return feel.stableUs;
    case P_LOCK:      return feel.lockoutMs;
    case P_STEPS:     return feel.stepsPerClick;
    case P_INVERT:    return feel.invert;
    case P_ACCEL:     return feel.accelOn;
    case P_FAST_MS:   return feel.accelFastMs;
    case P_MED_MS:    return feel.accelMedMs;
    case P_FAST_MUL:  return feel.accelFastMul;
    case P_MED_MUL:   return feel.accelMedMul;
  }
  return 0;
}

static void paramSet(int id, int v) {
  switch (id) {
    case P_STABLE:    feel.stableUs     = (uint16_t)clampi(v, 200, 8000); break;
    case P_LOCK:      feel.lockoutMs    = (uint16_t)clampi(v, 0, 80); break;
    case P_STEPS:     feel.stepsPerClick= (v <= 1) ? 1 : (v <= 2) ? 2 : 4; break;
    case P_INVERT:    feel.invert       = v ? 1 : 0; break;
    case P_ACCEL:     feel.accelOn      = v ? 1 : 0; break;
    case P_FAST_MS:   feel.accelFastMs  = (uint16_t)clampi(v, 20, 250); break;
    case P_MED_MS:    feel.accelMedMs   = (uint16_t)clampi(v, 40, 400); break;
    case P_FAST_MUL:  feel.accelFastMul = (uint8_t)clampi(v, 1, 10); break;
    case P_MED_MUL:   feel.accelMedMul  = (uint8_t)clampi(v, 1, 6); break;
  }
}

static void paramNudge(int id, int dir) {
  if (id == P_INVERT || id == P_ACCEL) {
    paramSet(id, paramGet(id) ? 0 : 1);
    return;
  }
  if (id == P_STEPS) {
    if (dir > 0) {
      if (feel.stepsPerClick == 1) feel.stepsPerClick = 2;
      else if (feel.stepsPerClick == 2) feel.stepsPerClick = 4;
    } else {
      if (feel.stepsPerClick == 4) feel.stepsPerClick = 2;
      else if (feel.stepsPerClick == 2) feel.stepsPerClick = 1;
    }
    return;
  }
  int step = 1;
  if (id == P_STABLE) step = 100;
  if (id == P_LOCK) step = 2;
  if (id == P_FAST_MS || id == P_MED_MS) step = 10;
  paramSet(id, paramGet(id) + dir * step);
}

static void saveFeel() {
  prefs.begin("feel5", false);
  prefs.putUShort("su", feel.stableUs);
  prefs.putUShort("lo", feel.lockoutMs);
  prefs.putUChar("spc", feel.stepsPerClick);
  prefs.putUChar("inv", feel.invert);
  prefs.putUChar("ac", feel.accelOn);
  prefs.putUShort("af", feel.accelFastMs);
  prefs.putUShort("am", feel.accelMedMs);
  prefs.putUChar("xf", feel.accelFastMul);
  prefs.putUChar("xm", feel.accelMedMul);
  prefs.end();
}

static void loadFeel() {
  prefs.begin("feel5", true);
  feel.stableUs      = prefs.getUShort("su", feel.stableUs);
  feel.lockoutMs     = prefs.getUShort("lo", feel.lockoutMs);
  feel.stepsPerClick = prefs.getUChar("spc", feel.stepsPerClick);
  feel.invert        = prefs.getUChar("inv", feel.invert);
  feel.accelOn       = prefs.getUChar("ac", feel.accelOn);
  feel.accelFastMs   = prefs.getUShort("af", feel.accelFastMs);
  feel.accelMedMs    = prefs.getUShort("am", feel.accelMedMs);
  feel.accelFastMul  = prefs.getUChar("xf", feel.accelFastMul);
  feel.accelMedMul   = prefs.getUChar("xm", feel.accelMedMul);
  prefs.end();
}

static int accelMul() {
  if (!feel.accelOn) return 1;
  uint32_t now = millis();
  uint32_t dt = now - lastDetentMs;
  lastDetentMs = now;
  if (dt < feel.accelFastMs) return feel.accelFastMul;
  if (dt < feel.accelMedMs)  return feel.accelMedMul;
  return 1;
}

static void onDetent(int dir) {
  if (feel.invert) dir = -dir;
  if (mode == MODE_PLAY) {
    value = clampi(value + dir * accelMul(), VALUE_MIN, VALUE_MAX);
  } else if (mode == MODE_MENU) {
    menuIndex = clampi(menuIndex + dir, 0, P_COUNT - 1);
  } else {
    paramNudge(menuIndex, dir);
  }
  dirty = true;
}

static void pollEncoder() {
  uint32_t nowUs = micros();
  uint32_t nowMs = millis();
  if ((int32_t)(nowMs - lockUntilMs) < 0) return;

  uint8_t ab = (uint8_t)((digitalRead(PIN_CLK) << 1) | digitalRead(PIN_DT));

  if (ab != rawAB) {
    rawAB = ab;
    rawSinceUs = nowUs;
    return;
  }
  if ((nowUs - rawSinceUs) < feel.stableUs) return;
  if (ab == stableAB) return;

  int8_t step = ENC_TABLE[((stableAB << 2) | ab) & 0x0F];
  stableAB = ab;
  if (step == 0) return;

  cycleAccum = (int8_t)(cycleAccum + step);

  int need = feel.stepsPerClick < 1 ? 4 : feel.stepsPerClick;
  if (cycleAccum >= need) {
    cycleAccum = 0;
    lockUntilMs = nowMs + feel.lockoutMs;
    onDetent(+1);
  } else if (cycleAccum <= -need) {
    cycleAccum = 0;
    lockUntilMs = nowMs + feel.lockoutMs;
    onDetent(-1);
  }
}

static void handleButton() {
  static bool lastStable = true;
  static bool lastRaw = true;
  static uint32_t lastChange = 0;
  static uint32_t pressStart = 0;
  static bool longFired = false;

  bool raw = digitalRead(PIN_BTN);
  uint32_t now = millis();

  if (raw != lastRaw) {
    lastRaw = raw;
    lastChange = now;
  }
  if (now - lastChange < BTN_DEBOUNCE_MS) return;

  if (raw == lastStable) {
    if (!lastStable && !longFired && (now - pressStart >= BTN_LONG_MS)) {
      longFired = true;
      if (mode == MODE_PLAY) mode = MODE_MENU;
      else {
        saveFeel();
        mode = MODE_PLAY;
      }
      dirty = true;
    }
    return;
  }

  lastStable = raw;
  if (!raw) {
    pressStart = now;
    longFired = false;
  } else if (!longFired) {
    if (mode == MODE_PLAY) mode = MODE_MENU;
    else if (mode == MODE_MENU) mode = MODE_EDIT;
    else mode = MODE_MENU;
    dirty = true;
  }
}

static void drawPlay() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("Wert   kurz: Menue");

  char buf[8];
  snprintf(buf, sizeof(buf), "%3d", value);
  display.setTextSize(3);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(buf, 0, 0, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - (int)w) / 2, 20);
  display.print(buf);

  int barW = map(value, VALUE_MIN, VALUE_MAX, 0, SCREEN_WIDTH - 4);
  display.drawRect(0, 56, SCREEN_WIDTH, 8, SSD1306_WHITE);
  if (barW > 0) display.fillRect(2, 58, barW, 4, SSD1306_WHITE);
  display.display();
}

static void drawMenu() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(mode == MODE_EDIT ? "Aendern  kurz: zur." : "Menue   kurz: edit");

  int start = menuIndex - 1;
  if (start < 0) start = 0;
  if (start > P_COUNT - 3) start = max(0, P_COUNT - 3);

  for (int i = 0; i < 3; i++) {
    int id = start + i;
    if (id >= P_COUNT) break;
    int y = 16 + i * 16;
    bool sel = (id == menuIndex);
    if (sel) display.fillRect(0, y - 2, SCREEN_WIDTH, 14, SSD1306_WHITE);
    display.setTextColor(sel ? SSD1306_BLACK : SSD1306_WHITE);
    display.setCursor(2, y);
    display.print(PARAM_NAME[id]);
    display.setCursor(96, y);
    display.print(paramGet(id));
  }
  display.display();
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_CLK, INPUT_PULLUP);
  pinMode(PIN_DT,  INPUT_PULLUP);
  pinMode(PIN_BTN, INPUT_PULLUP);
  loadFeel();

  rawAB = stableAB =
      (uint8_t)((digitalRead(PIN_CLK) << 1) | digitalRead(PIN_DT));
  rawSinceUs = micros();

  Wire.begin(PIN_SDA, PIN_SCL);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println("OLED nicht gefunden");
    for (;;) delay(1000);
  }
}

void loop() {
  pollEncoder();
  handleButton();

  uint32_t now = millis();
  if (dirty && now - lastDraw >= OLED_MIN_REFRESH_MS) {
    dirty = false;
    lastDraw = now;
    if (mode == MODE_PLAY) drawPlay();
    else drawMenu();
  }
}