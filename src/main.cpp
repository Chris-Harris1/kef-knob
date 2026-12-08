// KEF LS50 Wireless II remote for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8.
//
// Core 1 (Arduino loop): LVGL, touch, haptics, UI, updates over Wi-Fi.
// Core 0: Wi-Fi, knob sampling, KEF event polling and commands.

#include <Arduino.h>
#include <lvgl.h>

#include "album_art.h"
#include "board.h"
#include "kef_client.h"
#include "ota.h"
#include "ui.h"

namespace {

// Internal RAM is the scarce resource (Wi-Fi packet buffers live there), so
// report it, including the low-water mark, once a minute.
void logMemory() {
  static uint32_t lastMs = 0;
  if (millis() - lastMs < 60000) return;
  lastMs = millis();
  Serial.printf("[mem] internal free %u (lowest %u), PSRAM free %u\n",
                heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  if (board::onBattery())
    Serial.printf("[power] battery %.2f V (rail %.2f V)\n", board::batteryVolts(), board::supplyVolts());
  else
    Serial.printf("[power] USB %.2f V\n", board::supplyVolts());
}

// While the screen is dimmed or off nobody is looking: slow the CPU and let
// Wi-Fi doze, longer once the screen is off. Both come back the moment the
// knob is touched or turned.
void applyPowerSaving() {
  static kef::PowerSave applied = kef::PowerSave::Off;
  const kef::PowerSave level = board::isScreenOff() ? kef::PowerSave::Deep
                               : board::isDimmed()  ? kef::PowerSave::Light
                                                    : kef::PowerSave::Off;
  if (level == applied) return;
  if ((level == kef::PowerSave::Off) != (applied == kef::PowerSave::Off))
    setCpuFrequencyMhz(level == kef::PowerSave::Off ? 240 : 80);
  applied = level;
  kef::setPowerSave(level);
}

}  // namespace

void setup() {
  Serial.begin(115200);
  board::begin();
  ui::begin();
  art::begin();
  kef::begin();
}

void loop() {
  static uint32_t appliedRevision = UINT32_MAX;

  board::poll();

  board::InputEvent input;
  while (board::nextInput(input)) ui::handleInput(input);

  const uint32_t rev = kef::revision();
  if (rev != appliedRevision) {
    const kef::State state = kef::snapshot();
    appliedRevision = state.revision;
    ui::applyState(state);
  }

  // With the screen off there's nothing to draw: LVGL is left alone (a touch
  // is watched for instead) and the loop mostly sleeps. A knob turn still
  // ends the wait at once.
  const bool screenOff = board::isScreenOff();
  if (screenOff) board::pollWakeTouch();
  ui::tick();
  if (!screenOff) lv_timer_handler();
  ota::poll();
  applyPowerSaving();
  logMemory();
  board::waitForInput(screenOff ? 50 : board::isDimmed() ? 20 : 4);
}
