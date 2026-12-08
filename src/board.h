// Hardware layer for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8:
// ST77916 QSPI panel, CST816D touch, rotary knob, DRV2605L haptics, backlight.
#pragma once

#include <Arduino.h>

namespace board {

// The knob only turns; it has no push switch.
enum class Input : uint8_t {
  RotateCw,
  RotateCcw,
};

struct InputEvent {
  Input type;
  uint32_t timeMs;  // when the knob produced it (for volume acceleration)
};

// Powers up the panel, touch controller and haptics, initialises LVGL
// (lv_init) and registers the display and touch input with it.
void begin();

// Fades the backlight. Call every loop().
void poll();

// Pops the next knob event. Returns false when the queue is empty.
bool nextInput(InputEvent &out);
// Waits up to `ms` for a knob event (without taking it), so an idle loop can
// sleep and still answer the knob at once.
void waitForInput(uint32_t ms);

// A short haptic click (no-op if haptics are off or the driver is missing).
void click();
// A lighter tick for a knob step that changed something.
void detent();

// --- Page slides, done outside LVGL ---------------------------------------
// LVGL redraws every widget for every frame of a scroll. A slide instead
// copies rows of two pre-rendered 360x360 RGB565 pages straight to the panel.
// The page images must be in the panel's byte order: pass each one through
// toPanelOrder() once after rendering it.
void toPanelOrder(uint16_t *pixels, size_t count);
//
// Shows `left` shifted left by `offset` px (0..360) with `right` filling in.
void slideFrame(const uint16_t *left, const uint16_t *right, uint32_t strideBytes, int offset);
// Shows the bottom `offset` rows (0..360) of `over` at the top of the screen,
// covering `under`, as when a panel is pulled down over a page.
void coverFrame(const uint16_t *under, const uint16_t *over, uint32_t strideBytes, int offset);
// Hands the screen back to LVGL (a full redraw is requested) and logs how
// long the slide's frames took.
void endSlide();
// Direct touch read for tracking a swipe while LVGL is paused.
bool readTouchPoint(int16_t &x, int16_t &y);
// Make LVGL see "no touch" until the finger lifts (the swipe owns it).
void ignoreTouchUntilRelease();
// The touch point LVGL last saw; false if not touching (or touch is ignored).
bool lastTouch(int16_t &x, int16_t &y);

// Backlight target (0-255); the change is faded in poll(). At 0 the panel's
// controller sleeps too, and wakes when the target rises again.
void setBacklightTarget(uint8_t level);
// Dimmed or off (at or below BACKLIGHT_DIM): the knob is idle.
bool isDimmed();
// The backlight is (going) off and the panel asleep. LVGL isn't run then, so
// call pollWakeTouch() instead: it notices a touch, lights the screen and
// keeps that touch from pressing anything.
bool isScreenOff();
bool pollWakeTouch();

// --- Power ------------------------------------------------------------------
// The 5 V rail, measured every 5 s: the USB supply when plugged in, otherwise
// the cell's voltage less the board's power-path drop. The board can't see a
// cell while on USB, nor whether it's charging.
float supplyVolts();
bool onUsb();
bool onBattery();
// The cell's voltage while onBattery(), with BATTERY_VOLTS_TRIM added back.
float batteryVolts();
// Deep sleep until the knob turns or the screen is touched. Waking restarts
// the firmware; wokeFromSleep() then says so, and a knob turn that woke it
// arrives as the first nextInput() event.
[[noreturn]] void deepSleep();
bool wokeFromSleep();

}  // namespace board
