#include "board.h"

#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <driver/gpio.h>
#include <driver/spi_master.h>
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
//
// The panel refreshes from its frame memory on its own clock, and its
// tearing-effect line isn't wired to the ESP32, so writes can't be synced to
// it. A frame that takes longer to write than one refresh shows as two
// half-frames with a tear between them. So pixels go out through pushRect(),
// which keeps the bus busy: rows are copied from PSRAM into one of two small
// DMA buffers in internal RAM while the other is being sent. Arduino_GFX's own
// path byte-swaps and sends 2 KB at a time and waits for each, which takes
// roughly twice as long for a full frame.

constexpr int kPanelHz = 80000000;

// Shared, so Arduino_GFX takes the SPI bus only while it sends a command and
// pushRect() can drive the same bus through its own device.
Arduino_ESP32QSPI *panelBus = new Arduino_ESP32QSPI(kPinLcdCs, kPinLcdClk, kPinLcdD0, kPinLcdD1, kPinLcdD2,
                                                    kPinLcdD3, true /* shared */);
// Rotation 2 sets MADCTL to 0xC0, turning the picture to suit the case.
Arduino_TFT *panel = new Arduino_ST77916(panelBus, kPinLcdReset, SCREEN_FLIP ? 2 : 0, true /* IPS */,
                                         kWidth, kHeight, 0, 0, 0, 0, kPanelInit, sizeof(kPanelInit));

// LVGL's draw buffer (PSRAM).
uint16_t *drawBuf = nullptr;
constexpr size_t kFrameBytes = kWidth * kHeight * 2;

// Pixels are sent in strips of up to this many: 12 full rows, 8.6 KB.
constexpr int kStripPixels = kWidth * 12;
uint16_t *strips[2];
spi_transaction_ext_t stripTrans[2];
spi_device_handle_t fastDevice = nullptr;  // null: fall back to Arduino_GFX

void initFastPath() {
  for (uint16_t *&s : strips)
    s = static_cast<uint16_t *>(heap_caps_aligned_alloc(16, kStripPixels * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  if (!strips[0] || !strips[1]) {
    Serial.println("[board] no internal RAM for display strips; using the slow path");
    for (uint16_t *&s : strips)
      if (!s) s = static_cast<uint16_t *>(heap_caps_malloc(kStripPixels * 2, MALLOC_CAP_8BIT));
    return;
  }
  // The same framing Arduino_ESP32QSPI uses: 8-bit command and 24-bit address
  // on one line, pixels on four. Chip select is driven by hand so it can stay
  // low across a whole frame.
  spi_device_interface_config_t cfg = {};
  cfg.command_bits = 8;
  cfg.address_bits = 24;
  cfg.mode = 0;
  cfg.clock_source = SPI_CLK_SRC_DEFAULT;
  cfg.clock_speed_hz = kPanelHz;
  cfg.spics_io_num = -1;
  cfg.flags = SPI_DEVICE_HALFDUPLEX;
  cfg.queue_size = 2;
  if (spi_bus_add_device(SPI2_HOST, &cfg, &fastDevice) != ESP_OK) {
    Serial.println("[board] couldn't add the display's fast path; using the slow path");
    fastDevice = nullptr;
  }
}

// RGB565 as LVGL stores it (little-endian) to the panel's byte order.
inline uint32_t swapPairs(uint32_t v) {
  return ((v & 0xFF00FF00u) >> 8) | ((v & 0x00FF00FFu) << 8);
}

void copySwapped(uint16_t *dst, const uint16_t *src, size_t count) {
  if ((reinterpret_cast<uintptr_t>(dst) | reinterpret_cast<uintptr_t>(src)) & 3) {
    for (size_t i = 0; i < count; ++i) dst[i] = __builtin_bswap16(src[i]);
    return;
  }
  auto *d = reinterpret_cast<uint32_t *>(dst);
  auto *s = reinterpret_cast<const uint32_t *>(src);
  for (size_t i = 0; i < count / 2; ++i) d[i] = swapPairs(s[i]);
  if (count & 1) dst[count - 1] = __builtin_bswap16(src[count - 1]);
}

// Sends a w x h rectangle at (x, y). `fill(dst, row, rows)` writes `rows` rows
// of w pixels, starting at `row` of the rectangle, into dst in the panel's
// byte order (big-endian RGB565).
template <typename Fill>
void pushRect(int x, int y, int w, int h, Fill fill) {
  const int rowsPerStrip = max(1, kStripPixels / w);

  if (!fastDevice) {
    // Arduino_GFX wants little-endian pixels and swaps them itself.
    for (int row = 0; row < h; row += rowsPerStrip) {
      const int rows = min(rowsPerStrip, h - row);
      fill(strips[0], row, rows);
      copySwapped(strips[0], strips[0], size_t(rows) * w);
      panel->draw16bitRGBBitmap(x, y + row, strips[0], w, rows);
    }
    return;
  }

  // Window and RAMWR through Arduino_GFX, so its cached window stays right.
  panel->startWrite();
  panel->writeAddrWindow(x, y, w, h);
  panel->endWrite();

  spi_device_acquire_bus(fastDevice, portMAX_DELAY);
  gpio_set_level(gpio_num_t(kPinLcdCs), 0);
  int inFlight = 0;
  spi_transaction_t *done;
  for (int row = 0, n = 0; row < h; row += rowsPerStrip, ++n) {
    const int rows = min(rowsPerStrip, h - row);
    const int i = n & 1;
    // Two strips are queued at most; wait for the one that used this buffer.
    if (inFlight == 2) {
      spi_device_get_trans_result(fastDevice, &done, portMAX_DELAY);
      --inFlight;
    }
    fill(strips[i], row, rows);

    spi_transaction_ext_t &t = stripTrans[i];
    memset(&t, 0, sizeof(t));
    if (n == 0) {
      // "Write memory continue" (0x3C) as a quad-data write (0x32).
      t.base.flags = SPI_TRANS_MODE_QIO;
      t.base.cmd = 0x32;
      t.base.addr = 0x003C00;
    } else {
      // More pixels, with no command or address in front.
      t.base.flags =
          SPI_TRANS_MODE_QIO | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_DUMMY;
    }
    t.base.tx_buffer = strips[i];
    t.base.length = size_t(rows) * w * 16;
    spi_device_queue_trans(fastDevice, &t.base, portMAX_DELAY);
    ++inFlight;
  }
  while (inFlight-- > 0) spi_device_get_trans_result(fastDevice, &done, portMAX_DELAY);
  gpio_set_level(gpio_num_t(kPinLcdCs), 1);
  spi_device_release_bus(fastDevice);
}

void flushDisplay(lv_display_t *display, const lv_area_t *area, uint8_t *pxMap) {
  const int w = lv_area_get_width(area);
  const auto *src = reinterpret_cast<const uint16_t *>(pxMap);
  pushRect(area->x1, area->y1, w, lv_area_get_height(area), [&](uint16_t *dst, int row, int rows) {
    copySwapped(dst, src + size_t(row) * w, size_t(rows) * w);
  });
  lv_display_flush_ready(display);
}

// Timing of slide frames, logged when the slide ends.
uint32_t slideFrames = 0;
uint32_t slideMicros = 0;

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

bool writeRegAcked(uint8_t addr, uint8_t reg, uint8_t value) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

// The controller's own power saving (its "auto sleep": after a couple of idle
// seconds it scans slowly). Off while the screen is on, because a napping
// controller is slow to notice the first touch. On while the screen is off
// and through deep sleep, where that first touch only has to wake things.
// A napping controller may not answer, so a failed write is retried.
bool touchNapWanted = false;
bool touchNapApplied = true;  // the controller's default after a reset
uint32_t touchNapRetryMs = 0;

void applyTouchNap() {
  if (touchNapWanted == touchNapApplied || int32_t(millis() - touchNapRetryMs) < 0) return;
  // 0xFE is DisAutoSleep.
  if (writeRegAcked(kAddrTouch, 0xFE, touchNapWanted ? 0x00 : 0x01))
    touchNapApplied = touchNapWanted;
  else
    touchNapRetryMs = millis() + 200;
}

void initTouch() {
  pinMode(kPinTouchInt, INPUT_PULLUP);
  pinMode(kPinTouchReset, OUTPUT);
  digitalWrite(kPinTouchReset, LOW);
  delay(20);
  digitalWrite(kPinTouchReset, HIGH);
  delay(60);
  applyTouchNap();
}

// ---------------------------------------------------------------------------
// Knob

QueueHandle_t inputQueue;
TaskHandle_t knobTaskHandle;

void IRAM_ATTR onKnobEdge() {
  BaseType_t woken = pdFALSE;
  vTaskNotifyGiveFromISR(knobTaskHandle, &woken);
  if (woken) portYIELD_FROM_ISR();
}

void pushInput(Input type) {
  const InputEvent ev{type, millis()};
  xQueueSend(inputQueue, &ev, 0);
}

// Sampled every 1 ms rather than edge-triggered: the edges ring, so counting
// them double-counts, and the lines occasionally dip together for a moment.
// A level only counts once it has held for two samples, and a detent is the
// first settled state with exactly one line low after both were high.
//
// Sampling only runs while the knob moves: once both lines have settled high
// the task waits for an edge interrupt, so an idle knob costs nothing.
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
    if (candidate == kIdle && count >= kStableSamples) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // until the next edge
      continue;
    }
    vTaskDelay(1);
  }
}

// A knob turn that woke the board from deep sleep is long over by the time
// the knob task runs, so it's queued here from the wake cause.
void queueWakeTurn() {
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT1) return;
  const uint64_t pins = esp_sleep_get_ext1_wakeup_status();
  const bool cwLine = pins & (1ULL << kPinKnobCw);
  const bool ccwLine = pins & (1ULL << kPinKnobCcw);
  if (cwLine == ccwLine) return;  // a touch, or can't tell
  const bool cw = cwLine != ENCODER_REVERSE;
  pushInput(cw ? Input::RotateCw : Input::RotateCcw);
}

// ---------------------------------------------------------------------------
// Haptics (DRV2605L driving a linear resonant actuator)

bool hapticReady = false;
bool hapticStandby = false;  // in standby while the screen is dimmed or off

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

// The haptic driver's standby (MODE bit 6) cuts its idle draw. playEffect()
// takes it out again when a click is wanted.
void setHapticStandby(bool standby) {
  if (!hapticReady || standby == hapticStandby) return;
  writeReg(kAddrHaptic, 0x01, standby ? 0x40 : 0x00);
  hapticStandby = standby;
}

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

  if (!panel->begin(kPanelHz)) Serial.println("[board] panel init failed");
  panel->fillScreen(0x0000);
  initFastPath();

  drawBuf = static_cast<uint16_t *>(heap_caps_malloc(kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

  pinMode(kPinKnobCw, INPUT_PULLUP);
  pinMode(kPinKnobCcw, INPUT_PULLUP);
  queueWakeTurn();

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

  xTaskCreatePinnedToCore(knobTask, "knob", 2048, nullptr, 2, &knobTaskHandle, 0);
  attachInterrupt(kPinKnobCw, onKnobEdge, CHANGE);
  attachInterrupt(kPinKnobCcw, onKnobEdge, CHANGE);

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

  // Nobody's looking: haptics to standby. The touch controller naps once the
  // screen is fully off.
  setHapticStandby(isDimmed());
  touchNapWanted = TOUCH_NAP && isScreenOff();
  applyTouchNap();
}

bool nextInput(InputEvent &out) {
  return xQueueReceive(inputQueue, &out, 0) == pdTRUE;
}

void waitForInput(uint32_t ms) {
  InputEvent ev;
  xQueuePeek(inputQueue, &ev, pdMS_TO_TICKS(ms));
}

bool pollWakeTouch() {
  // The touch line goes low on a touch, so it's checked every loop; the
  // controller is only asked over I2C when it's low (to be sure, as a line
  // stuck low would otherwise keep the screen on) and every 250 ms in case
  // the line was missed.
  static uint32_t nextReadMs = 0;
  if (digitalRead(kPinTouchInt) && int32_t(millis() - nextReadMs) < 0) return false;
  nextReadMs = millis() + 250;
  int16_t x, y;
  const bool touched = readTouchPoint(x, y);
  if (touched) {
    swallowTouch = true;  // this touch only wakes the screen
    lv_display_trigger_activity(nullptr);
  }
  return touched;
}

namespace {
uint8_t loadedEffect = HAPTIC_EFFECT;  // what initHaptics() put in the sequence

void playEffect(uint8_t effect) {
  if (!hapticReady || !effect) return;
  if (hapticStandby) {
    setHapticStandby(false);
    delay(1);  // let it come out of standby before GO
  }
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

void toPanelOrder(uint16_t *pixels, size_t count) {
  copySwapped(pixels, pixels, count);
}

void slideFrame(const uint16_t *left, const uint16_t *right, uint32_t strideBytes, int offset) {
  offset = constrain(offset, 0, kWidth);
  const uint32_t startUs = micros();

  const size_t leftBytes = (kWidth - offset) * 2;
  const size_t rightBytes = offset * 2;
  const auto *l = reinterpret_cast<const uint8_t *>(left) + offset * 2;
  const auto *r = reinterpret_cast<const uint8_t *>(right);
  pushRect(0, 0, kWidth, kHeight, [&](uint16_t *dst, int row, int rows) {
    for (int y = row; y < row + rows; ++y, dst += kWidth) {
      if (leftBytes) memcpy(dst, l + y * strideBytes, leftBytes);
      if (rightBytes) memcpy(dst + (kWidth - offset), r + y * strideBytes, rightBytes);
    }
  });

  slideMicros += micros() - startUs;
  ++slideFrames;
}

void coverFrame(const uint16_t *under, const uint16_t *over, uint32_t strideBytes, int offset) {
  offset = constrain(offset, 0, kHeight);
  const uint32_t startUs = micros();

  const auto *o = reinterpret_cast<const uint8_t *>(over);
  const auto *u = reinterpret_cast<const uint8_t *>(under);
  pushRect(0, 0, kWidth, kHeight, [&](uint16_t *dst, int row, int rows) {
    for (int y = row; y < row + rows; ++y, dst += kWidth) {
      // Rows above `offset` come from the bottom of the panel, the rest from the page.
      const uint8_t *src = y < offset ? o + (kHeight - offset + y) * strideBytes : u + y * strideBytes;
      memcpy(dst, src, kWidth * 2);
    }
  });

  slideMicros += micros() - startUs;
  ++slideFrames;
}

void endSlide() {
  if (slideFrames) {
    Serial.printf("[board] slide: %u frames, %.1f ms each\n", unsigned(slideFrames),
                  slideMicros / 1000.0f / slideFrames);
    slideFrames = slideMicros = 0;
  }
  // The slide drew over the screen, so have LVGL redraw it (the page dots and
  // any toast aren't in the page images).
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

bool isScreenOff() {
  return backlightTarget == 0;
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

  // Let the touch controller nap through sleep; a touch still wakes it.
  touchNapWanted = TOUCH_NAP;
  touchNapRetryMs = 0;
  applyTouchNap();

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
