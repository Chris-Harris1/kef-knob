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

// A short haptic click (no-op if haptics are off or the driver is missing).
void click();

// --- Page slides, done outside LVGL ---------------------------------------
// LVGL redraws every widget for every frame of a scroll. A slide instead
// copies rows of two pre-rendered 360x360 RGB565 pages into a frame buffer
// and pushes that to the panel in one go.
//
// Shows `left` shifted left by `offset` px (0..360) with `right` filling in.
void slideFrame(const uint16_t *left, const uint16_t *right, uint32_t strideBytes, int offset);
// Hands the screen back to LVGL (a full redraw is requested).
void endSlide();
// Direct touch read for tracking a swipe while LVGL is paused.
bool readTouchPoint(int16_t &x, int16_t &y);
// Make LVGL see "no touch" until the finger lifts (the swipe owns it).
void ignoreTouchUntilRelease();
// The touch point LVGL last saw; false if not touching (or touch is ignored).
bool lastTouch(int16_t &x, int16_t &y);

// Backlight target (0-255); the change is faded in poll().
void setBacklightTarget(uint8_t level);
bool isDimmed();

}  // namespace board
