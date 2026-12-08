// Round-screen UI: four swipeable pages (Sources | Volume | Now Playing |
// Colour), a pull-down control panel, and overlays for standby, connection
// status, firmware updates and a volume toast.
#pragma once

#include "board.h"
#include "kef_client.h"

namespace ui {

void begin();
void applyState(const kef::State &state);
void handleInput(const board::InputEvent &input);
void tick();  // progress bar, toast timeout, dimming, screen off and deep sleep

// Firmware update over Wi-Fi: progress (0-100), then the result.
void showUpdate(int percent);
void endUpdate(bool ok);

}  // namespace ui
