# KEF Knob (Waveshare edition)

A desk remote for **KEF LS50 Wireless II** speakers, built on the
**Waveshare ESP32-S3-Knob-Touch-LCD-1.8**: a 360×360 round touchscreen inside a
rotary knob in a metal case. It talks to the speakers directly over your LAN through
their local HTTP API, so there's no cloud and no hub.

This is a port of [kef-knob](https://github.com/Chris-Harris1/kef-knob), which targets the
Elecrow CrowPanel 2.1". The speaker client is the same. The display, input and layout are
rewritten for this board.

## What it does

| Page (swipe) | Shows | Touch | Knob |
|---|---|---|---|
| **Sources** (left) | Ring of Wi-Fi, Bluetooth, TV, Optical, Coaxial, Aux, with power in the middle | Tap a source to switch to it; tap ⏻ for standby/wake | Volume (a pop-up shows the level) |
| **Volume** (home) | 270° volume arc, big number, current source, mute | Drag the arc; tap the speaker button to mute; tap the source chip to jump to Sources | Volume (speeds up when you spin fast) |
| **Now Playing** | Title / artist / album over the darkened cover art, state, progress ring, time | ⏮ ⏯ ⏭ | Volume (a pop-up shows the level) |
| **Colour** (far right) | Ring of 8 accent colours, current one named in the middle | Tap a colour | Turn to preview colours live |

Swipe left or right anywhere except on the volume ring. The page follows your finger
and settles when you let go. Your colour choice is saved and survives a restart.

- Pull down from any page for the control panel: Standby, Mute and every source. Swipe it
  back up, tap the handle, or pick a source to close it.
- Buttons give a short haptic click when you touch them, and each knob step that changes the volume gives a lighter tick (none at 0 or the volume limit).
- In standby the screen shows a large wake button. Tap it to wake the speakers.
- Changes made elsewhere (KEF Connect app, remote, TV) appear live, and the screen lights up to show them.
- The screen dims after 30 s idle and turns off after a minute. A touch on a dimmed or dark screen only wakes it, so you won't press a button by accident.
- **On battery**, the knob goes into deep sleep after 90 seconds idle and wakes when you touch or turn it. It takes a second or two to reconnect. Turns made meanwhile, including the one that woke it, are applied to the volume once the speaker answers. On USB it stays awake so updates over Wi-Fi keep working. The control panel shows the battery level in place of its "CONTROLS" heading, and ⚡ CHARGING while on USB. The board can't see the battery while USB is connected (see Hardware notes).

### Differences from the CrowPanel version

This knob **doesn't press**. It only turns. So the knob gestures of the original are
replaced by touch:

| CrowPanel | Here |
|---|---|
| Press: mute / play-pause / select | Tap the mute, play or source button |
| Double-press: next page | Swipe |
| Long-press: standby | ⏻ on the Sources page |
| Press to wake from standby | Tap the wake button |
| Turn on Sources to move a highlight | Turn changes volume on every page except Colour |

## Setup

1. **Give the speaker a fixed IP.** In your router, add a DHCP reservation for the
   primary LS50 W2. You can find its IP in KEF Connect under the speaker's settings, or in
   your router's client list.
2. **Add your details:**
   ```
   copy include\secrets.example.h include\secrets.h
   ```
   Then edit `include/secrets.h` and set `WIFI_SSID` and `WIFI_PASSWORD`. The knob finds the
   speaker by itself if it's on the same subnet. If it's on another one (a separate VLAN, say),
   set `KEF_SUBNET` too. Multicast discovery doesn't cross VLANs, so the knob asks each address
   in the subnet instead (about 15 s, or 45 s on a weak link), and remembers the one that
   answers.
   The ESP32 only supports **2.4 GHz** Wi-Fi.
3. **Build and flash** with [PlatformIO](https://platformio.org/). The VS Code extension
   works, or use the CLI:
   ```
   pio run -t upload
   pio device monitor
   ```
   Connect the board with USB-C. If upload fails, hold **BOOT**, tap **RESET**, release
   BOOT and try again.
4. **Later updates can go over Wi-Fi.** Once the knob is running this firmware it answers
   as `kef-remote.local`:
   ```
   pio run -e ota -t upload
   ```
   The knob shows its progress and restarts when done. The first time, Windows Firewall
   may ask to let Python through; allow it, as the knob connects back to your PC to fetch
   the firmware. To require a password, see `OTA_PASSWORD` in `secrets.example.h`.

The first build downloads the pioarduino platform (Arduino core 3 / ESP-IDF 5) and takes
several minutes. Later builds are quick. The platform is pinned to release 55.03.39, the last
on Arduino core 3: pioarduino's "stable" link has moved on to core 4 / ESP-IDF 6, which LVGL
9.1 doesn't build with.

## Customising

`include/config.h`:

- default colour theme (before one is picked on the Colour page)
- starting brightness, dim level and dim timeout (the control panel's slider sets your own brightness)
- power saving: screen-off and deep-sleep timeouts (`SCREEN_OFF_AFTER_MS`, `SLEEP_AFTER_MS`, `SLEEP_ON_USB`), and the touch controller's own low-power mode (`TOUCH_NAP`)
- knob direction (`ENCODER_REVERSE`)
- screen orientation (`SCREEN_FLIP`)
- haptics on/off and which effect plays (`HAPTICS`, `HAPTIC_EFFECT`)

The themes themselves are the `kThemes` list in `src/ui.cpp`. Add or change entries there,
keeping eight for the swatch ring.

## Project layout

```
platformio.ini        board, PSRAM, flash and library versions
include/config.h      user tunables
include/secrets.h     Wi-Fi and speaker IP (git-ignored)
include/lv_conf.h     LVGL 9.1 configuration
src/board.*           panel (ST77916 QSPI), touch (CST816D), knob, haptics (DRV2605L), backlight
src/panel_init.h      ST77916 register init sequence (Waveshare's values)
src/kef_client.*      KEF API: event long-poll and command sender (FreeRTOS tasks, core 0)
src/ui.*              LVGL UI: pages, control panel, overlays, input handling
src/ota.*             firmware updates over Wi-Fi (ArduinoOTA)
src/album_art.*       cover art: download, JPEG decode, crop and darken (task on core 0)
src/lv_mem_psram.c    puts LVGL's memory in PSRAM so internal RAM is left for Wi-Fi
src/fonts/            Montserrat fonts generated with lv_font_conv (Latin-1 for track info)
docs/KEF_API.md       the speaker API reference
```

## How it talks to the speakers

The firmware subscribes to the speaker's event queue (`/api/event/modifyQueue`) and
long-polls it (`/api/event/pollQueue`), so changes show up within milliseconds and no
polling loop runs.

Commands go out on a separate task. Each change updates the screen immediately (an
optimistic update) and is then sent to the speaker. If you spin the knob quickly, the
changes are merged and only the latest volume is sent. Speaker echoes of in-between
values are ignored for a moment so the arc doesn't jitter. See
[docs/KEF_API.md](docs/KEF_API.md) for the endpoint list.

## How the display works

The ST77916 keeps its own copy of the frame, so the ESP32 only sends what changed.
LVGL renders dirty areas into a buffer in PSRAM, and the flush pushes them over a
4-bit QSPI bus at 80 MHz (a full 360×360 frame is about 260 KB). Arduino_GFX sets up
the panel and sends commands; pixels go out through `board::pushRect`, which copies rows
from PSRAM into two small DMA buffers in internal RAM and keeps one sending while it fills
the other.

Page swipes don't go through LVGL. Each page is pre-rendered into an image in PSRAM while
it's idle, stored in the panel's byte order. A swipe copies rows of the two page images
straight into those DMA buffers (`board::slideFrame`, and `trackSwipe` in `ui.cpp`).

The panel's tearing-effect line isn't wired to the ESP32, so frames can't be synced to its
refresh, and a frame that takes longer to send than one refresh tears. Sending is kept as
fast as the bus allows so that a tear, when there is one, is between two nearly identical
frames. The serial log shows the time per frame after each swipe
(`[board] slide: <frames> frames, <time> ms each`).

## Hardware notes

Pins come from Waveshare's demo code and schematic
([wiki](https://www.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8)). Some behaviour was
measured by the community
([teetotum-rs hardware notes](https://github.com/teetotum-rs/firmware/tree/main/docs/hardware)):

- **Display (ST77916, QSPI):** CS=14, CLK=13, D0-D3=15-18, RST=21. Backlight on GPIO47 (PWM).
  The panel is mounted upside down in the case, so `SCREEN_FLIP` turns both the picture
  (MADCTL 0xC0) and the touch coordinates.
- **I²C (SDA=11, SCL=12):** CST816D touch @0x15 (INT=9, RST=10) and DRV2605L haptics @0x5A.
- **Knob (GPIO8 / GPIO7):** these are not a quadrature pair. Each detent pulses one line low,
  GPIO8 for clockwise and GPIO7 for counter-clockwise. While the knob moves, the lines are
  sampled every 1 ms and a level only counts once it's stable, because the edges ring and count
  double. Once both settle high, sampling stops until an edge interrupt.
- **Haptics enable (GPIO38):** the DRV2605L answers on I²C either way, but its output stage
  stays off unless this pin is high. Never send it a device reset (MODE = 0x80). On this board
  that makes the chip drop off its address until the next power cycle.
- **Battery sense (GPIO1):** a 10k/10k divider on the board's 5 V rail, not on the cell. On USB
  it reads the USB supply (about 4.6-4.7 V), cell or not. On battery it reads the cell less the power
  path's drop (about 0.1 V), which `BATTERY_VOLTS_TRIM` adds back. The charger is on the daughter
  board and has no status line to the ESP32-S3, so charging can't be detected, only USB power.
- The board also has a second MCU (a classic ESP32), an audio DAC, a microphone and a TF slot.
  This firmware doesn't use any of them.

## Troubleshooting

- **Stuck on "Searching for speakers":** the serial log lists every web server the search found
  (`[kef] searching ...`). If the speaker isn't among them, check `KEF_SUBNET` and that your router
  lets the knob's network reach the speaker's. From a PC,
  `http://<speaker IP>/api/getData?path=settings:/deviceName&roles=value` should return its name.
  If there's more than one KEF speaker, set `KEF_NAME`.
- **Picture upside down, or touches land in the wrong place:** flip `SCREEN_FLIP` in `config.h`.
- **Knob turns the wrong way:** set `ENCODER_REVERSE 1` in `config.h`.
- **No haptic click:** check the serial log for `[board] haptic driver not found`. If the click
  is too strong or weak, try another `HAPTIC_EFFECT`, or set `HAPTICS 0`.
- **Volume lags or commands fail (`[kef] setData ... slow/failed` on serial):** usually a weak Wi-Fi
  link. On mesh networks the ESP32 tends to join whichever node answers first, so the knob scans and
  joins the strongest node itself. If the signal later drops below −60 dBm, it rescans every 30 s and
  moves when another node is at least 10 dB stronger (logged as `[wifi] roaming`). If nothing better
  is found, it waits 5 minutes before scanning again. If no node reaches it well, add one nearer the knob.
- **Serial log:** `pio device monitor` shows connection events, slow or failed commands, and a
  once-a-minute `[mem]` line. Internal RAM should stay well above 20 KB, since Wi-Fi needs it.

## Credits and licence

- KEF API details are from the community's reverse engineering, especially
  [pykefcontrol](https://github.com/N0ciple/pykefcontrol). This project isn't affiliated
  with KEF.
- Pin map and panel init values are from
  [Waveshare's demo code](https://www.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8).
  The knob, touch orientation and haptics behaviour are from the
  [teetotum-rs hardware notes](https://github.com/teetotum-rs/firmware/tree/main/docs/hardware).
- UI built with [LVGL](https://lvgl.io) (MIT). Panel driver from
  [Arduino_GFX](https://github.com/moononournation/Arduino_GFX).
- Fonts in `src/fonts/` are generated from [Montserrat](https://github.com/JulietaUla/Montserrat)
  and are covered by the SIL Open Font License 1.1 (see `src/fonts/OFL.txt`).

The project's own code is under the MIT licence (see `LICENSE`).
