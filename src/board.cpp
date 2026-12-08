#include "board.h"

#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <lvgl.h>

#include "config.h"
#include "panel_init.h"

// Pin map from Waveshare's demo code and schematic for the
// ESP32-S3-Knob-Touch-LCD-1.8, checked against the community's measurements:
// https://github.com/teetotum-rs/firmware/tree/main/docs/hardware

namespace board {
namespace {

constexpr int kWidth = 360;
constexpr int kHeight = 360;

constexpr int kPinLcdCs = 14;
constexpr int kPinLcdClk = 13;
constexpr int kPinLcdD0 = 15;
constexpr int kPinLcdD1 = 16;
constexpr int kPinLcdD2 = 17;
constexpr int kPinLcdD3 = 18;
constexpr int kPinLcdReset = 21;
constexpr int kPinBacklight = 47;

constexpr int kPinSda = 11;  // touch and haptics share this bus
constexpr int kPinScl = 12;
constexpr int kPinTouchReset = 10;
constexpr int kPinTouchInt = 9;  // pulled low while a finger is down

// The board's 5 V rail through a 10k/10k divider (R62/R63 in the schematic).
// On USB that's the USB supply, about 4.6-4.7 V whether a cell is fitted or
// not; on battery it's the cell less the drop through the board's power path.
// The charger lives on the daughter board and tells the ESP32-S3 nothing.
constexpr int kPinSupplySense = 1;

// The knob lines aren't a quadrature pair: each detent pulls one of them low
// for 15-30 ms, GPIO8 for clockwise and GPIO7 for counter-clockwise.
constexpr int kPinKnobCw = 8;
constexpr int kPinKnobCcw = 7;

// The DRV2605L answers on I2C regardless, but its output stage stays off
// unless this is high. (It doubles as the UART to the board's second chip,
// which idles high, so holding it high is safe.)
constexpr int kPinHapticEnable = 38;

constexpr uint8_t kAddrTouch = 0x15;
constexpr uint8_t kAddrHaptic = 0x5A;

void writeReg(uint8_t addr, uint8_t reg, uint8_t value) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(value);
  Wire.endTransmission();
}

// ---------------------------------------------------------------------------
// Display
//
// The ST77916 has its own frame memory, so unlike an RGB panel nothing streams
// from PSRAM: LVGL renders changed areas into a PSRAM buffer and the flush
// pushes them over QSPI at 80 MHz.

Arduino_DataBus *panelBus =
    new Arduino_ESP32QSPI(kPinLcdCs, kPinLcdClk, kPinLcdD0, kPinLcdD1, kPinLcdD2, kPinLcdD3);
// Rotation 2 sets MADCTL to 0xC0, turning the picture to suit the case.
Arduino_GFX *panel = new Arduino_ST77916(panelBus, kPinLcdReset, SCREEN_FLIP ? 2 : 0, true /* IPS */,
                                         kWidth, kHeight, 0, 0, 0, 0, kPanelInit, sizeof(kPanelInit));

// LVGL's draw buffer. Page slides also compose their frames in it, since LVGL
// isn't drawing while a slide runs.
uint16_t *drawBuf = nullptr;
constexpr size_t kFrameBytes = kWidth * kHeight * 2;

void flushDisplay(lv_display_t *display, const lv_area_t *area, uint8_t *pxMap) {
  panel->draw16bitRGBBitmap(area->x1, area->y1, reinterpret_cast<uint16_t *>(pxMap),
                            lv_area_get_width(area), lv_area_get_height(area));
  lv_display_flush_ready(display);
}

// ---------------------------------------------------------------------------
// Touch (CST816D)

// While set, LVGL is told "no touch" until the finger lifts: used when a touch
// wakes a dimmed screen (so it can't press whatever was under it) and when a
// page swipe takes over the finger.
bool swallowTouch = false;

// Last raw sample, for swipe detection in the UI.
bool lastTouchDown = false;
int16_t lastTouchX = 0, lastTouchY = 0;

void readTouch(lv_indev_t *, lv_indev_data_t *data) {
  static int16_t stableX = -1;
  static int16_t stableY = -1;

  int16_t x, y;
  lastTouchDown = readTouchPoint(x, y);
  if (!lastTouchDown) {
    swallowTouch = false;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  lastTouchX = x;
  lastTouchY = y;
  if (isDimmed()) {
    swallowTouch = true;
    lv_display_trigger_activity(nullptr);
  }
  if (swallowTouch) {
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  // Ignore jitter of a few pixels so held buttons don't redraw constantly.
  if (stableX < 0 || abs(x - stableX) >= 3 || abs(y - stableY) >= 3) {
    stableX = x;
    stableY = y;
  }
  data->point.x = stableX;
  data->point.y = stableY;
  data->state = LV_INDEV_STATE_PRESSED;
}

void initTouch() {
  pinMode(kPinTouchReset, OUTPUT);
  digitalWrite(kPinTouchReset, LOW);
  delay(20);
  digitalWrite(kPinTouchReset, HIGH);
  delay(60);
  // DisAutoSleep: otherwise the controller naps after a few seconds and the
  // first touch only wakes it.
  writeReg(kAddrTouch, 0xFE, 0x01);
}

// ---------------------------------------------------------------------------
// Knob

QueueHandle_t inputQueue;

void pushInput(Input type) {
  const InputEvent ev{type, millis()};
  xQueueSend(inputQueue, &ev, 0);
}

// Sampled every 1 ms rather than edge-triggered: the edges ring, so counting
// them double-counts, and the lines occasionally dip together for a moment.
// A level only counts once it has held for two samples, and a detent is the
// first settled state with exactly one line low after both were high.
void knobTask(void *) {
  constexpr uint8_t kIdle = 0b11;  // bit 1 = CW line, bit 0 = CCW line; high = idle
  constexpr uint8_t kCw = 0b01;
  constexpr uint8_t kCcw = 0b10;
  constexpr int kStableSamples = 2;

  uint8_t candidate = kIdle;
  int count = kStableSamples;
  bool armed = true;  // cleared by a detent until the knob returns to idle
  for (;;) {
    const uint8_t now = (digitalRead(kPinKnobCw) ? 0b10 : 0) | (digitalRead(kPinKnobCcw) ? 0b01 : 0);
    if (now != candidate) {
      candidate = now;
      count = 1;
    } else if (count < kStableSamples && ++count == kStableSamples) {
      if (candidate == kIdle) {
        armed = true;
      } else if (armed && (candidate == kCw || candidate == kCcw)) {
        armed = false;
        const bool cw = (candidate == kCw) != ENCODER_REVERSE;
        pushInput(cw ? Input::RotateCw : Input::RotateCcw);
      }
    }
    vTaskDelay(1);
  }
}

// ---------------------------------------------------------------------------
// Haptics (DRV2605L driving a linear resonant actuator)

bool hapticReady = false;

void initHaptics() {
  if (!HAPTICS) return;
  pinMode(kPinHapticEnable, OUTPUT);
  digitalWrite(kPinHapticEnable, HIGH);
  delay(2);

  Wire.beginTransmission(kAddrHaptic);
  if (Wire.endTransmission() != 0) {
    Serial.println("[board] haptic driver not found");
    return;
  }
  // Never write MODE = 0x80 (device reset): on this board the chip drops off
  // its address until the next power cycle.
  writeReg(kAddrHaptic, 0x01, 0x00);  // MODE: out of standby, internal trigger
  writeReg(kAddrHaptic, 0x1A, 0xB6);  // FEEDBACK: LRA, otherwise the defaults
  writeReg(kAddrHaptic, 0x03, 0x06);  // LIBRARY: the LRA effect library
  writeReg(kAddrHaptic, 0x04, HAPTIC_EFFECT);  // sequence: one effect...
  writeReg(kAddrHaptic, 0x05, 0x00);           // ...then stop
  hapticReady = true;
}

// ---------------------------------------------------------------------------
// Backlight

uint8_t backlightLevel = 0;
uint8_t backlightTarget = BACKLIGHT_ACTIVE;
bool panelAsleep = false;  // sent SLPIN once the backlight faded to 0

// ---------------------------------------------------------------------------
// Supply

float supply = 0;
uint32_t nextSupplyMs = 0;

void sampleSupply() {
  uint32_t mv = 0;
  for (int i = 0; i < 16; ++i) mv += analogReadMilliVolts(kPinSupplySense);
  const float volts = mv / 16.0f * 2 / 1000.0f;
  nextSupplyMs = millis() + 5000;
  // Smooth over Wi-Fi's load spikes, but follow a plug or unplug at once.
  if (supply == 0 || fabsf(volts - supply) > 0.3f)
    supply = volts;
  else
    supply += (volts - supply) * 0.4f;
}

}  // namespace

void begin() {
  inputQueue = xQueueCreate(32, sizeof(InputEvent));

  // deepSleep() held the haptic driver off; let go of the pin.
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis(gpio_num_t(kPinHapticEnable));
  sampleSupply();

  ledcAttach(kPinBacklight, 20000, 8);
  ledcWrite(kPinBacklight, 0);

  Wire.begin(kPinSda, kPinScl, 300000);
  initTouch();
  initHaptics();

  if (!panel->begin(80000000)) Serial.println("[board] panel init failed");
  panel->fillScreen(0x0000);

  drawBuf = static_cast<uint16_t *>(heap_caps_malloc(kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

  pinMode(kPinKnobCw, INPUT_PULLUP);
  pinMode(kPinKnobCcw, INPUT_PULLUP);

  lv_init();
  lv_tick_set_cb([]() -> uint32_t { return millis(); });

  lv_display_t *display = lv_display_create(kWidth, kHeight);
  lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
  lv_display_set_flush_cb(display, flushDisplay);
  // Partial mode: only changed areas are rendered and sent to the panel.
  lv_display_set_buffers(display, drawBuf, nullptr, kFrameBytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

  lv_indev_t *touchIndev = lv_indev_create();
  lv_indev_set_type(touchIndev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(touchIndev, readTouch);
  lv_indev_set_display(touchIndev, display);

  xTaskCreatePinnedToCore(knobTask, "knob", 2048, nullptr, 2, nullptr, 0);

  Serial.printf("[board] ready. internal RAM free %u, PSRAM free %u\n",
                heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

void poll() {
  if (backlightTarget > 0 && panelAsleep) {
    panel->displayOn();
    panelAsleep = false;
  }
  // Fade the backlight a few steps per loop.
  if (backlightLevel != backlightTarget) {
    const int diff = int(backlightTarget) - int(backlightLevel);
    const int step = diff > 0 ? max(1, diff / 6) : min(-1, diff / 10);
    backlightLevel = uint8_t(int(backlightLevel) + step);
    ledcWrite(kPinBacklight, backlightLevel);
  }
  // Once dark, the panel's controller can sleep too (it keeps its picture).
  if (backlightLevel == 0 && backlightTarget == 0 && !panelAsleep) {
    panel->displayOff();
    panelAsleep = true;
  }
  if (int32_t(millis() - nextSupplyMs) >= 0) sampleSupply();
}

bool nextInput(InputEvent &out) {
  return xQueueReceive(inputQueue, &out, 0) == pdTRUE;
}

namespace {
uint8_t loadedEffect = HAPTIC_EFFECT;  // what initHaptics() put in the sequence

void playEffect(uint8_t effect) {
  if (!hapticReady || !effect) return;
  if (effect != loadedEffect) {
    writeReg(kAddrHaptic, 0x04, effect);
    loadedEffect = effect;
  }
  writeReg(kAddrHaptic, 0x0C, 0x01);  // GO (restarts the effect if one is playing)
}
}  // namespace

void click() {
  playEffect(HAPTIC_EFFECT);
}

void detent() {
  playEffect(HAPTIC_KNOB_EFFECT);
}

void slideFrame(const uint16_t *left, const uint16_t *right, uint32_t strideBytes, int offset) {
  offset = constrain(offset, 0, kWidth);

  uint16_t *dst = drawBuf;
  const size_t leftBytes = (kWidth - offset) * 2;
  const size_t rightBytes = offset * 2;
  const auto *l = reinterpret_cast<const uint8_t *>(left) + offset * 2;
  const auto *r = reinterpret_cast<const uint8_t *>(right);
  for (int y = 0; y < kHeight; ++y) {
    if (leftBytes) memcpy(dst, l, leftBytes);
    if (rightBytes) memcpy(dst + (kWidth - offset), r, rightBytes);
    dst += kWidth;
    l += strideBytes;
    r += strideBytes;
  }
  panel->draw16bitRGBBitmap(0, 0, drawBuf, kWidth, kHeight);
}

void coverFrame(const uint16_t *under, const uint16_t *over, uint32_t strideBytes, int offset) {
  offset = constrain(offset, 0, kHeight);

  uint16_t *dst = drawBuf;
  const size_t rowBytes = kWidth * 2;
  const auto *o = reinterpret_cast<const uint8_t *>(over) + (kHeight - offset) * strideBytes;
  for (int y = 0; y < offset; ++y, dst += kWidth, o += strideBytes) memcpy(dst, o, rowBytes);
  const auto *u = reinterpret_cast<const uint8_t *>(under) + offset * strideBytes;
  for (int y = offset; y < kHeight; ++y, dst += kWidth, u += strideBytes) memcpy(dst, u, rowBytes);
  panel->draw16bitRGBBitmap(0, 0, drawBuf, kWidth, kHeight);
}

void endSlide() {
  // The slide drew over LVGL's buffer and the screen, so have it redraw both.
  lv_obj_invalidate(lv_screen_active());
}

bool readTouchPoint(int16_t &x, int16_t &y) {
  // Finger count, then X high/low, Y high/low.
  Wire.beginTransmission(kAddrTouch);
  Wire.write(0x02);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(kAddrTouch, uint8_t(5)) != 5) return false;
  uint8_t d[5];
  for (uint8_t &b : d) b = Wire.read();
  if ((d[0] & 0x0F) == 0) return false;

  const int16_t rawX = ((d[1] & 0x0F) << 8) | d[2];
  const int16_t rawY = ((d[3] & 0x0F) << 8) | d[4];
  // The controller reports in the panel's own frame, so it needs the same
  // half turn as the picture.
  x = constrain(SCREEN_FLIP ? kWidth - 1 - rawX : rawX, 0, kWidth - 1);
  y = constrain(SCREEN_FLIP ? kHeight - 1 - rawY : rawY, 0, kHeight - 1);
  return true;
}

void ignoreTouchUntilRelease() {
  swallowTouch = true;
}

bool lastTouch(int16_t &x, int16_t &y) {
  x = lastTouchX;
  y = lastTouchY;
  return lastTouchDown && !swallowTouch;
}

void setBacklightTarget(uint8_t level) {
  backlightTarget = level;
}

bool isDimmed() {
  return backlightTarget <= BACKLIGHT_DIM;
}

float supplyVolts() {
  return supply;
}

bool onUsb() {
  return supply > 4.45f;
}

bool onBattery() {
  // A reading below a cell's range means something's off; count it as USB,
  // which keeps the knob awake.
  return supply >= 2.8f && !onUsb();
}

float batteryVolts() {
  return supply + BATTERY_VOLTS_TRIM;
}

void deepSleep() {
  Serial.printf("[board] sleeping (supply %.2f V)\n", supply);
  Serial.flush();
  ledcWrite(kPinBacklight, 0);  // R4 keeps the backlight off once the pin lets go
  if (!panelAsleep) panel->displayOff();

  // Haptic driver into standby, and its enable held low through sleep.
  if (hapticReady) writeReg(kAddrHaptic, 0x01, 0x40);
  pinMode(kPinHapticEnable, OUTPUT);
  digitalWrite(kPinHapticEnable, LOW);
  gpio_hold_en(gpio_num_t(kPinHapticEnable));
  gpio_deep_sleep_hold_en();

  // Wake on a knob detent (both lines have 10k pull-ups on the board) or a
  // touch. If the touch line is already low, it would wake us at once, so
  // leave it out rather than restart in a loop.
  uint64_t wakePins = (1ULL << kPinKnobCw) | (1ULL << kPinKnobCcw);
  pinMode(kPinTouchInt, INPUT);
  if (digitalRead(kPinTouchInt))
    wakePins |= 1ULL << kPinTouchInt;
  else
    Serial.println("[board] touch line is low; only the knob will wake");
  esp_sleep_enable_ext1_wakeup(wakePins, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

bool wokeFromSleep() {
  return esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1;
}

}  // namespace board
