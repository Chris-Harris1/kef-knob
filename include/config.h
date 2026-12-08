#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy include/secrets.example.h to include/secrets.h and set your Wi-Fi and speaker IP."
#endif

// Accent colour used until one is picked on the Colour page (index into
// kThemes in ui.cpp: 0 Copper, 1 Crimson, 2 Rose, 3 Violet, 4 Blue, 5 Teal,
// 6 Lime, 7 Gold). The on-device choice is saved and overrides this.
#define UI_DEFAULT_THEME 0

// Backlight levels (0-255) and how long before the screen dims. BACKLIGHT_ACTIVE
// is only the starting brightness: the slider in the control panel sets and
// saves your own.
#define BACKLIGHT_ACTIVE 230
#define BACKLIGHT_DIM    18
#define DIM_AFTER_MS     30000

// Power saving. Once dimmed, Wi-Fi dozes between beacons, the CPU slows down
// and the haptic driver goes to standby. After SCREEN_OFF_AFTER_MS idle the
// screen turns off, the UI stops drawing and Wi-Fi dozes longer; after
// SLEEP_AFTER_MS the knob goes into deep sleep until it's touched or turned.
// Waking takes a second or two to rejoin Wi-Fi; knob turns made meanwhile are
// applied to the volume once the speaker answers. 0 = never sleep.
#define SCREEN_OFF_AFTER_MS 60000
#define SLEEP_AFTER_MS      90000
// Sleep when not on battery too. Off by default so a knob on USB stays reachable for
// updates over Wi-Fi.
#define SLEEP_ON_USB        0

// Let the touch controller use its own low-power mode while the screen is off
// and during deep sleep. Set to 0 if a touch stops waking a dark screen
// reliably (the knob always does).
#define TOUCH_NAP 1

// Added to the battery reading (volts). The board measures the cell through its
// power path, which drops about 0.1 V, so a full cell read 86% uncorrected. To
// fine-tune, measure the cell with a multimeter while the knob runs on battery
// and add the difference from the "[power] battery" line on serial.
#define BATTERY_VOLTS_TRIM 0.12f

// Set to 1 if turning the knob clockwise lowers the volume.
#define ENCODER_REVERSE 0

// The panel sits upside down in the Waveshare case, so the picture (and touch)
// is turned 180 degrees. Set to 0 if the screen shows upside down for you.
#define SCREEN_FLIP 1

// Haptic click when a button is tapped (0 = off) and the DRV2605L ROM effect
// it plays (1 = strong click, 4 = sharp click, 7 = soft bump, 10 = double click).
#define HAPTICS         1
#define HAPTIC_EFFECT   1

// Tick played for each knob step that changes the volume (or colour); none at
// 0 or the volume limit, so the ends feel like a stop. 0 = no tick. Try
// 24-26 (sharp tick, strongest to softest) or 3 (strong click at 30%).
#define HAPTIC_KNOB_EFFECT 26
