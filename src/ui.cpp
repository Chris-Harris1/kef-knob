#include "ui.h"

#include <Preferences.h>
#include <lvgl.h>

#include "album_art.h"
#include "config.h"

LV_FONT_DECLARE(font_volume_100);
LV_FONT_DECLARE(font_title_24);
LV_FONT_DECLARE(font_body_18);
LV_FONT_DECLARE(font_small_14);
LV_IMAGE_DECLARE(kef_logo);

namespace ui {
namespace {

// ---------------------------------------------------------------------------
// Look

constexpr uint32_t kBg = 0x0A0A0C;
constexpr uint32_t kSurface = 0x17171C;
constexpr uint32_t kSurfacePressed = 0x2A2A32;
constexpr uint32_t kTrack = 0x1E1E24;
constexpr uint32_t kText = 0xF4F4F6;
constexpr uint32_t kTextDim = 0xA0A0AA;
constexpr uint32_t kTextFaint = 0x62626C;
constexpr uint32_t kMutedArc = 0x3C3C44;

// Accent colour themes, chosen on the Colour page and saved in flash.
struct Theme {
  const char *name;
  uint32_t accent;
  uint32_t ink;  // text/icons drawn on top of the accent
};
constexpr Theme kThemes[] = {
    {"Copper", 0xFF8A3D, 0x170B03}, {"Crimson", 0xE5484D, 0xFFFFFF},
    {"Rose", 0xF472B6, 0x1A0610},   {"Violet", 0x8B5CF6, 0xFFFFFF},
    {"Blue", 0x3B82F6, 0xFFFFFF},   {"Teal", 0x2DD4BF, 0x04201C},
    {"Lime", 0xA3E635, 0x142004},   {"Gold", 0xF5C542, 0x1F1700},
};
constexpr int kThemeCount = sizeof(kThemes) / sizeof(kThemes[0]);

int themeIndex = UI_DEFAULT_THEME;
uint32_t accent = kThemes[UI_DEFAULT_THEME].accent;
uint32_t accentPressed = (accent >> 1) & 0x7F7F7F;
uint32_t onAccent = kThemes[UI_DEFAULT_THEME].ink;

constexpr uint32_t kToastMs = 1400;

lv_color_t col(uint32_t hex) {
  return lv_color_hex(hex);
}

// ---------------------------------------------------------------------------
// Widgets

enum Page : uint8_t { kPageSources, kPageVolume, kPagePlayer, kPageTheme, kPageCount };
// The pull-down control panel is snapshotted like a page, in the slot after them.
constexpr int kPanel = kPageCount;
constexpr int kSnapCount = kPageCount + 1;

struct SourceButton {
  kef::Source source;
  const char *icon;
  lv_obj_t *btn;
  lv_obj_t *iconLabel;
  lv_obj_t *nameLabel;
};

// Clockwise from the top of the ring.
SourceButton sourceButtons[] = {
    {kef::Source::Wifi, LV_SYMBOL_WIFI},       {kef::Source::Bluetooth, LV_SYMBOL_BLUETOOTH},
    {kef::Source::Tv, LV_SYMBOL_VIDEO},        {kef::Source::Optical, LV_SYMBOL_CHARGE},
    {kef::Source::Coaxial, LV_SYMBOL_GPS},     {kef::Source::Analog, LV_SYMBOL_AUDIO},
};
constexpr int kSourceCount = sizeof(sourceButtons) / sizeof(sourceButtons[0]);
constexpr lv_point_t kRingPos[kSourceCount] = {
    {0, -114}, {99, -57}, {99, 57}, {0, 114}, {-99, 57}, {-99, -57},
};

lv_obj_t *dotRow, *dots[kPageCount];

// Pages sit side by side; the active one is on screen at x = 0 and the others
// just off it (not hidden, so they can still be snapshotted).
lv_obj_t *content[kSnapCount];
Page activePage = kPageVolume;
int pendingPage = -1;  // page change requested from an LVGL callback, run in tick()

// Page snapshots for smooth swipes: while a page is idle it's rendered once
// into `snap`, and a swipe slides those images (see board::slideFrame) rather
// than having LVGL redraw every widget on every frame.
lv_draw_buf_t *snap[kSnapCount];
bool snapStale[kSnapCount];  // all set in begin()
uint32_t staleSinceMs[kSnapCount];
constexpr uint32_t kSnapshotDelayMs = 250;  // let a page settle before re-rendering it

void markStale(int page) {
  if (!snapStale[page]) staleSinceMs[page] = millis();
  snapStale[page] = true;
}

lv_obj_t *volArc, *volNumber, *volCaption, *muteBtn, *muteIcon;
lv_obj_t *chip, *chipIcon, *chipLabel;

lv_obj_t *powerBtn, *powerIcon;

lv_obj_t *progressArc, *playerStatus, *titleLabel, *artistLabel, *albumLabel;
lv_obj_t *prevBtn, *playBtn, *nextBtn, *playBtnIcon, *timeLabel;

// Darkened cover art behind the player. Two descriptors, alternated, so LVGL
// never mistakes a new picture for the one it already has.
lv_obj_t *artImage;
lv_image_dsc_t artDsc[2];
int artSlot = 0;
bool hasArt = false;

// Pull-down control panel. It sits just above the screen when closed.
struct PanelSource {
  lv_obj_t *btn, *iconLabel, *nameLabel;
} panelSources[kSourceCount];
lv_obj_t *panelMuteBtn, *panelMuteIcon, *panelMuteLabel;
lv_obj_t *panelCaption, *brightSlider;
bool panelOpen = false;
int pendingPanel = -1;  // open (1) or close (0) requested from an LVGL callback, run in tick()

lv_obj_t *standbyOverlay, *standbyName, *wakeIcon;
lv_obj_t *connOverlay, *connTitle, *connDetail, *spinner;

lv_obj_t *toast, *toastIcon, *toastLabel;
uint32_t toastHideAt = 0;

lv_obj_t *updateOverlay, *updateArc, *updateLabel;
uint32_t updateHideAt = 0;

lv_obj_t *themeSwatches[kThemeCount];
lv_obj_t *themeChecks[kThemeCount];
lv_obj_t *themeName;
// Screen brightness from the control panel's slider. Kept above the dim level
// so a dimmed screen is always darker than an active one.
constexpr uint8_t kMinBrightness = 30;
static_assert(kMinBrightness > BACKLIGHT_DIM, "the dimmed screen must be darker than the dimmest setting");
uint8_t brightness = BACKLIGHT_ACTIVE;

Preferences prefs;
uint32_t saveSettingsAtMs = 0;  // debounced so turning the knob doesn't wear the flash

void applyTheme(int index, bool save);
void setPanel(bool open);

kef::State shown;
bool haveState = false;
uint32_t lastDetentMs = 0;

// Knob turns made while the knob reconnects after deep sleep (including the
// one that woke it), applied once the speaker answers. Turns older than this
// are dropped: by then it's unclear they were meant for the volume.
int wakeSteps = 0;
constexpr uint32_t kWakeStepsWindowMs = 15000;

// ---------------------------------------------------------------------------
// Helpers

lv_obj_t *makeLabel(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text = "") {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, col(color), 0);
  lv_label_set_text(l, text);
  return l;
}

// A haptic click when a finger lands on the button, standing in for the
// physical click the knob doesn't have.
void addHaptic(lv_obj_t *obj) {
  lv_obj_add_event_cb(obj, [](lv_event_t *) { board::click(); }, LV_EVENT_PRESSED, nullptr);
}

lv_obj_t *makeCircleButton(lv_obj_t *parent, int size, uint32_t bg, uint32_t bgPressed) {
  lv_obj_t *b = lv_button_create(parent);
  lv_obj_remove_style_all(b);
  lv_obj_set_size(b, size, size);
  lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(b, col(bg), 0);
  lv_obj_set_style_bg_color(b, col(bgPressed), LV_STATE_PRESSED);
  lv_obj_set_style_transform_width(b, -2, LV_STATE_PRESSED);
  lv_obj_set_style_transform_height(b, -2, LV_STATE_PRESSED);
  lv_obj_set_style_opa(b, LV_OPA_30, LV_STATE_DISABLED);
  addHaptic(b);
  return b;
}

lv_obj_t *makeOverlay() {
  lv_obj_t *o = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(o);
  lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_color(o, col(kBg), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);  // swallow touches meant for pages underneath
  lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  return o;
}

void setText(lv_obj_t *label, const char *text) {
  // Re-setting identical text would restart scrolling labels and redraw for nothing.
  if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

void setEnabled(lv_obj_t *btn, bool enabled) {
  if (lv_obj_has_state(btn, LV_STATE_DISABLED) == enabled) {
    if (enabled)
      lv_obj_remove_state(btn, LV_STATE_DISABLED);
    else
      lv_obj_add_state(btn, LV_STATE_DISABLED);
  }
}

void setHidden(lv_obj_t *obj, bool hidden) {
  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
    if (hidden)
      lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else
      lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  }
}

const char *sourceIcon(kef::Source source) {
  for (const auto &s : sourceButtons)
    if (s.source == source) return s.icon;
  return LV_SYMBOL_AUDIO;
}

void formatTime(char *out, size_t size, uint32_t ms) {
  const uint32_t s = ms / 1000;
  snprintf(out, size, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

// ---------------------------------------------------------------------------
// Rendering

void renderDots(Page page) {
  for (int i = 0; i < kPageCount; ++i) {
    lv_obj_set_width(dots[i], i == page ? 16 : 6);
    lv_obj_set_style_bg_color(dots[i], col(i == page ? accent : kTextFaint), 0);
  }
}

void renderVolume() {
  markStale(kPageVolume);
  const bool muted = shown.muted;
  char buf[8];
  snprintf(buf, sizeof(buf), "%d", shown.volume);

  if (!lv_obj_has_state(volArc, LV_STATE_PRESSED)) lv_arc_set_value(volArc, shown.volume);
  setText(volNumber, buf);
  setText(toastLabel, buf);
  setText(toastIcon, muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);

  lv_obj_set_style_arc_color(volArc, col(muted ? kMutedArc : accent), LV_PART_INDICATOR);
  lv_obj_set_style_text_color(volNumber, col(muted ? kTextFaint : kText), 0);
  setText(volCaption, muted ? "MUTED" : "VOLUME");
  lv_obj_set_style_text_color(volCaption, col(muted ? accent : kTextFaint), 0);

  setText(muteIcon, muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
  lv_obj_set_style_bg_color(muteBtn, col(muted ? accent : kSurface), 0);
  lv_obj_set_style_text_color(muteIcon, col(muted ? onAccent : kText), 0);

  markStale(kPanel);
  setText(panelMuteIcon, muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
  setText(panelMuteLabel, muted ? "Muted" : "Mute");
  lv_obj_set_style_bg_color(panelMuteBtn, col(muted ? accent : kSurface), 0);
  lv_obj_set_style_bg_color(panelMuteBtn, col(muted ? accentPressed : kSurfacePressed), LV_STATE_PRESSED);
  lv_obj_set_style_text_color(panelMuteIcon, col(muted ? onAccent : kText), 0);
  lv_obj_set_style_text_color(panelMuteLabel, col(muted ? onAccent : kText), 0);
}

void renderSource() {
  markStale(kPageVolume);  // source chip
  markStale(kPageSources);
  const kef::Source src = shown.source;
  setText(chipIcon, sourceIcon(src));
  setText(chipLabel, src == kef::Source::Unknown ? "Source" : kef::sourceLabel(src));

  markStale(kPanel);
  for (int i = 0; i < kSourceCount; ++i) {
    const bool active = shown.poweredOn && sourceButtons[i].source == src;
    for (lv_obj_t *btn : {sourceButtons[i].btn, panelSources[i].btn}) {
      lv_obj_set_style_bg_color(btn, col(active ? accent : kSurface), 0);
      lv_obj_set_style_bg_color(btn, col(active ? accentPressed : kSurfacePressed), LV_STATE_PRESSED);
    }
    for (lv_obj_t *icon : {sourceButtons[i].iconLabel, panelSources[i].iconLabel})
      lv_obj_set_style_text_color(icon, col(active ? onAccent : kText), 0);
    for (lv_obj_t *name : {sourceButtons[i].nameLabel, panelSources[i].nameLabel})
      lv_obj_set_style_text_color(name, col(active ? onAccent : kTextDim), 0);
  }
  lv_obj_set_style_text_color(powerIcon, col(shown.poweredOn ? accent : kTextFaint), 0);
}

void renderPlayer() {
  markStale(kPagePlayer);
  const kef::Source src = shown.source;
  const bool streaming = src == kef::Source::Wifi || src == kef::Source::Bluetooth;
  const bool playing = shown.playState == kef::PlayState::Playing;

  const char *title = shown.title;
  const char *artist = shown.artist;
  if (!*title) title = streaming ? "Nothing playing" : kef::sourceLabel(src);
  if (!*artist && !streaming) artist = "External input";
  setText(titleLabel, title);
  setText(artistLabel, artist);
  setText(albumLabel, shown.album);

  char status[48];
  const char *stateText = playing ? "PLAYING" : shown.playState == kef::PlayState::Paused ? "PAUSED" : "IDLE";
  char sourceUpper[16] = {};
  const char *label = kef::sourceLabel(src);
  for (size_t i = 0; label[i] && i < sizeof(sourceUpper) - 1; ++i) sourceUpper[i] = toupper(label[i]);
  snprintf(status, sizeof(status), "%s  \xC2\xB7  %s", sourceUpper, stateText);  // middle dot
  setText(playerStatus, status);

  setText(playBtnIcon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
  setEnabled(playBtn, shown.canPlayPause);
  setEnabled(prevBtn, shown.canSkip);
  setEnabled(nextBtn, shown.canSkip);
  // The play triangle looks off-centre without a nudge.
  lv_obj_align(playBtnIcon, LV_ALIGN_CENTER, playing ? 0 : 2, 0);

  // The faintest grey gets lost over a picture.
  for (lv_obj_t *label : {playerStatus, albumLabel, timeLabel})
    lv_obj_set_style_text_color(label, col(hasArt ? kTextDim : kTextFaint), 0);
}

void showArt(const uint16_t *pixels) {
  hasArt = pixels != nullptr;
  if (hasArt) {
    artSlot ^= 1;
    artDsc[artSlot].data = reinterpret_cast<const uint8_t *>(pixels);
    lv_image_set_src(artImage, &artDsc[artSlot]);
  }
  setHidden(artImage, !hasArt);
  renderPlayer();  // label contrast; also marks the page for a new snapshot
}

void renderProgress() {
  uint32_t pos = shown.positionMs;
  if (shown.playState == kef::PlayState::Playing) pos += millis() - shown.positionStampMs;
  const uint32_t dur = shown.durationMs;
  if (dur && pos > dur) pos = dur;

  const int value = dur ? int(uint64_t(pos) * 1000 / dur) : 0;
  if (lv_arc_get_value(progressArc) != value) lv_arc_set_value(progressArc, value);

  char a[12], b[12], text[28] = "";
  if (dur) {
    formatTime(a, sizeof(a), pos);
    formatTime(b, sizeof(b), dur);
    snprintf(text, sizeof(text), "%s / %s", a, b);
  } else if (pos) {
    formatTime(text, sizeof(text), pos);
  }
  // The progress clock isn't worth a re-snapshot every second; a swipe
  // refreshes the player snapshot itself if music is playing.
  setText(timeLabel, text);
}

bool takeSnapshot(int page) {
  lv_obj_update_layout(content[page]);
  if (!snap[page]) snap[page] = lv_snapshot_create_draw_buf(content[page], LV_COLOR_FORMAT_RGB565);
  if (!snap[page] ||
      lv_snapshot_take_to_draw_buf(content[page], LV_COLOR_FORMAT_RGB565, snap[page]) != LV_RESULT_OK)
    return false;
  // Slides send these straight to the panel, so store them in its byte order.
  board::toPanelOrder(reinterpret_cast<uint16_t *>(snap[page]->data),
                      snap[page]->header.stride / 2 * snap[page]->header.h);
  snapStale[page] = false;
  return true;
}

// Called from tick(): re-renders at most one out-of-date page snapshot, once
// it has been unchanged for a moment and nothing is being touched, so swipes
// can usually start instantly.
void refreshSnapshots() {
  if (board::isScreenOff()) return;  // nobody can swipe; wait until it's back
  lv_indev_t *touch = lv_indev_get_next(nullptr);
  if (touch && lv_indev_get_state(touch) == LV_INDEV_STATE_PRESSED) return;
  const uint32_t now = millis();
  for (int i = 0; i < kSnapCount; ++i) {
    if (snapStale[i] && now - staleSinceMs[i] >= kSnapshotDelayMs) {
      takeSnapshot(i);
      return;
    }
  }
}

void renderOverlays() {
  const bool connecting = !shown.wifiConnected || !shown.reachable;
  setHidden(connOverlay, !connecting);
  if (connecting) {
    if (!shown.wifiConnected) {
      setText(connTitle, "Connecting to Wi-Fi");
      setText(connDetail, WIFI_SSID);
    } else if (shown.searching) {
      setText(connTitle, "Searching for speakers");
      setText(connDetail, shown.searchSubnet);
    } else {
      setText(connTitle, "Looking for speakers");
      setText(connDetail, shown.host);
    }
  }
  setHidden(standbyOverlay, connecting || shown.poweredOn);
  if (connecting || !shown.poweredOn) setPanel(false);  // an overlay now covers it
  setText(standbyName, *shown.speakerName ? shown.speakerName : "KEF LS50 Wireless II");
}

void showToast() {
  if (activePage == kPageVolume && !panelOpen) return;
  setHidden(toast, false);
  toastHideAt = millis() + kToastMs;
}

// ---------------------------------------------------------------------------
// Actions

// Page changes slide, so they run from tick() rather than inside an LVGL
// event callback (the slide takes over the screen while it runs).
void goToPage(Page page) {
  pendingPage = page;
}

void togglePower() {
  if (shown.poweredOn)
    kef::standby();
  else
    kef::powerOn();
}

void changeVolume(int direction, uint32_t timeMs) {
  // Spin faster, move further.
  const uint32_t gap = timeMs - lastDetentMs;
  lastDetentMs = timeMs;
  const int step = gap < 30 ? 3 : gap < 70 ? 2 : 1;
  const kef::State now = kef::snapshot();
  const int volume = constrain(now.volume + direction * step, 0, now.maxVolume);
  if (volume != now.volume) board::detent();  // silent at the ends, like a stop
  kef::setVolume(volume);
  showToast();
}

// ---------------------------------------------------------------------------
// Pages

void buildVolumePage(lv_obj_t *tile) {
  volArc = lv_arc_create(tile);
  lv_obj_set_size(volArc, 340, 340);
  lv_obj_center(volArc);
  lv_arc_set_bg_angles(volArc, 135, 45);  // 270° sweep, gap at the bottom
  lv_arc_set_range(volArc, 0, 100);
  // Only the ring itself takes touches; without this the arc claims its whole
  // bounding box (nearly the full page) and swallows every page swipe.
  lv_obj_add_flag(volArc, LV_OBJ_FLAG_ADV_HITTEST);
  lv_obj_set_ext_click_area(volArc, 6);  // a little slack for fingers on the ring
  lv_obj_set_style_pad_all(volArc, 4, LV_PART_MAIN);
  lv_obj_set_style_arc_width(volArc, 20, LV_PART_MAIN);
  lv_obj_set_style_arc_color(volArc, col(kTrack), LV_PART_MAIN);
  lv_obj_set_style_arc_width(volArc, 20, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(volArc, col(accent), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(volArc, col(kText), LV_PART_KNOB);
  lv_obj_set_style_pad_all(volArc, 2, LV_PART_KNOB);
  lv_obj_set_style_shadow_width(volArc, 0, LV_PART_KNOB);
  lv_obj_add_event_cb(
      volArc, [](lv_event_t *) { kef::setVolume(lv_arc_get_value(volArc)); },
      LV_EVENT_VALUE_CHANGED, nullptr);

  chip = lv_button_create(tile);
  lv_obj_remove_style_all(chip);
  lv_obj_set_size(chip, LV_SIZE_CONTENT, 34);
  lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(chip, col(kSurface), 0);
  lv_obj_set_style_bg_color(chip, col(kSurfacePressed), LV_STATE_PRESSED);
  lv_obj_set_style_pad_hor(chip, 14, 0);
  lv_obj_set_style_pad_column(chip, 8, 0);
  lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_align(chip, LV_ALIGN_CENTER, 0, -74);
  chipIcon = makeLabel(chip, &lv_font_montserrat_16, accent, LV_SYMBOL_WIFI);
  chipLabel = makeLabel(chip, &lv_font_montserrat_16, kText, "Source");
  addHaptic(chip);
  lv_obj_add_event_cb(chip, [](lv_event_t *) { goToPage(kPageSources); }, LV_EVENT_CLICKED, nullptr);

  // Logo above the source chip. It's alpha-only, so it's drawn in the recolour.
  lv_obj_t *logo = lv_image_create(tile);
  lv_image_set_src(logo, &kef_logo);
  // 50% grey: its heavy strokes look brighter than text of the same colour.
  lv_obj_set_style_image_recolor(logo, col(0x808080), 0);
  lv_obj_set_style_image_recolor_opa(logo, LV_OPA_COVER, 0);
  lv_obj_align(logo, LV_ALIGN_CENTER, 0, -116);

  volNumber = makeLabel(tile, &font_volume_100, kText, "--");
  lv_obj_align(volNumber, LV_ALIGN_CENTER, 0, 2);

  volCaption = makeLabel(tile, &lv_font_montserrat_12, kTextFaint, "VOLUME");
  lv_obj_set_style_text_letter_space(volCaption, 3, 0);
  lv_obj_align(volCaption, LV_ALIGN_CENTER, 0, 62);

  muteBtn = makeCircleButton(tile, 50, kSurface, kSurfacePressed);
  lv_obj_align(muteBtn, LV_ALIGN_CENTER, 0, 111);
  muteIcon = makeLabel(muteBtn, &lv_font_montserrat_20, kText, LV_SYMBOL_VOLUME_MAX);
  lv_obj_center(muteIcon);
  lv_obj_add_event_cb(muteBtn, [](lv_event_t *) { kef::setMuted(!shown.muted); }, LV_EVENT_CLICKED, nullptr);
}

void buildSourcesPage(lv_obj_t *tile) {
  for (int i = 0; i < kSourceCount; ++i) {
    SourceButton &s = sourceButtons[i];
    s.btn = makeCircleButton(tile, 80, kSurface, kSurfacePressed);
    lv_obj_align(s.btn, LV_ALIGN_CENTER, kRingPos[i].x, kRingPos[i].y);
    s.iconLabel = makeLabel(s.btn, &lv_font_montserrat_20, kText, s.icon);
    lv_obj_align(s.iconLabel, LV_ALIGN_CENTER, 0, -9);
    s.nameLabel = makeLabel(s.btn, &lv_font_montserrat_12, kTextDim, kef::sourceLabel(s.source));
    lv_obj_align(s.nameLabel, LV_ALIGN_CENTER, 0, 18);
    lv_obj_add_event_cb(
        s.btn,
        [](lv_event_t *e) {
          const int index = int(intptr_t(lv_event_get_user_data(e)));
          kef::setSource(sourceButtons[index].source);
        },
        LV_EVENT_CLICKED, (void *)intptr_t(i));
  }

  powerBtn = makeCircleButton(tile, 66, kSurface, kSurfacePressed);
  lv_obj_center(powerBtn);
  powerIcon = makeLabel(powerBtn, &lv_font_montserrat_24, kTextFaint, LV_SYMBOL_POWER);
  lv_obj_center(powerIcon);
  lv_obj_add_event_cb(powerBtn, [](lv_event_t *) { togglePower(); }, LV_EVENT_CLICKED, nullptr);
}

void buildPlayerPage(lv_obj_t *tile) {
  // First, so everything else draws on top of it.
  artImage = lv_image_create(tile);
  lv_obj_set_size(artImage, art::kSize, art::kSize);
  lv_obj_center(artImage);
  lv_obj_add_flag(artImage, LV_OBJ_FLAG_HIDDEN);
  for (lv_image_dsc_t &d : artDsc) {
    d.header.magic = LV_IMAGE_HEADER_MAGIC;
    d.header.cf = LV_COLOR_FORMAT_RGB565;
    d.header.w = art::kSize;
    d.header.h = art::kSize;
    d.header.stride = art::kSize * 2;
    d.data_size = art::kSize * art::kSize * 2;
  }

  progressArc = lv_arc_create(tile);
  lv_obj_set_size(progressArc, 352, 352);
  lv_obj_center(progressArc);
  lv_arc_set_rotation(progressArc, 270);
  lv_arc_set_bg_angles(progressArc, 0, 360);
  lv_arc_set_range(progressArc, 0, 1000);
  lv_arc_set_value(progressArc, 0);
  lv_obj_remove_style(progressArc, nullptr, LV_PART_KNOB);
  lv_obj_remove_flag(progressArc, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_pad_all(progressArc, 0, LV_PART_MAIN);
  lv_obj_set_style_arc_width(progressArc, 5, LV_PART_MAIN);
  lv_obj_set_style_arc_color(progressArc, col(kTrack), LV_PART_MAIN);
  lv_obj_set_style_arc_width(progressArc, 5, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(progressArc, col(accent), LV_PART_INDICATOR);

  playerStatus = makeLabel(tile, &font_small_14, kTextFaint);
  lv_obj_set_style_text_letter_space(playerStatus, 1, 0);
  lv_obj_align(playerStatus, LV_ALIGN_CENTER, 0, -114);

  titleLabel = makeLabel(tile, &font_title_24, kText);
  lv_obj_set_width(titleLabel, 260);
  lv_obj_set_style_text_align(titleLabel, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(titleLabel, LV_LABEL_LONG_SCROLL_CIRCULAR);
  lv_obj_align(titleLabel, LV_ALIGN_CENTER, 0, -74);

  artistLabel = makeLabel(tile, &font_body_18, kTextDim);
  lv_obj_set_width(artistLabel, 256);
  lv_obj_set_style_text_align(artistLabel, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(artistLabel, LV_LABEL_LONG_DOT);
  lv_obj_align(artistLabel, LV_ALIGN_CENTER, 0, -39);

  albumLabel = makeLabel(tile, &font_small_14, kTextFaint);
  lv_obj_set_width(albumLabel, 244);
  lv_obj_set_style_text_align(albumLabel, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_long_mode(albumLabel, LV_LABEL_LONG_DOT);
  lv_obj_align(albumLabel, LV_ALIGN_CENTER, 0, -13);

  prevBtn = makeCircleButton(tile, 56, kSurface, kSurfacePressed);
  lv_obj_align(prevBtn, LV_ALIGN_CENTER, -90, 54);
  lv_obj_center(makeLabel(prevBtn, &lv_font_montserrat_20, kText, LV_SYMBOL_PREV));
  lv_obj_add_event_cb(prevBtn, [](lv_event_t *) { kef::previousTrack(); }, LV_EVENT_CLICKED, nullptr);

  playBtn = makeCircleButton(tile, 80, accent, accentPressed);
  lv_obj_align(playBtn, LV_ALIGN_CENTER, 0, 54);
  playBtnIcon = makeLabel(playBtn, &lv_font_montserrat_24, onAccent, LV_SYMBOL_PLAY);
  lv_obj_align(playBtnIcon, LV_ALIGN_CENTER, 2, 0);
  lv_obj_add_event_cb(playBtn, [](lv_event_t *) { kef::playPause(); }, LV_EVENT_CLICKED, nullptr);

  nextBtn = makeCircleButton(tile, 56, kSurface, kSurfacePressed);
  lv_obj_align(nextBtn, LV_ALIGN_CENTER, 90, 54);
  lv_obj_center(makeLabel(nextBtn, &lv_font_montserrat_20, kText, LV_SYMBOL_NEXT));
  lv_obj_add_event_cb(nextBtn, [](lv_event_t *) { kef::nextTrack(); }, LV_EVENT_CLICKED, nullptr);

  timeLabel = makeLabel(tile, &font_small_14, kTextFaint);
  lv_obj_align(timeLabel, LV_ALIGN_CENTER, 0, 116);
}

// Colour page: a ring of accent swatches with the current one named in the
// middle. Tap one, or turn the knob to preview them live.
void buildThemePage(lv_obj_t *page) {
  // Clockwise from the top, 45 degrees apart.
  constexpr lv_point_t kPos[kThemeCount] = {
      {0, -112}, {80, -80}, {112, 0}, {80, 80}, {0, 112}, {-80, 80}, {-112, 0}, {-80, -80},
  };
  static_assert(kThemeCount == 8, "swatch ring is laid out for eight themes");
  for (int i = 0; i < kThemeCount; ++i) {
    lv_obj_t *swatch = makeCircleButton(page, 56, kThemes[i].accent, (kThemes[i].accent >> 1) & 0x7F7F7F);
    lv_obj_align(swatch, LV_ALIGN_CENTER, kPos[i].x, kPos[i].y);
    lv_obj_set_style_border_color(swatch, col(kText), 0);
    lv_obj_add_event_cb(
        swatch, [](lv_event_t *e) { applyTheme(int(intptr_t(lv_event_get_user_data(e))), true); },
        LV_EVENT_CLICKED, (void *)intptr_t(i));
    themeChecks[i] = makeLabel(swatch, &lv_font_montserrat_20, kThemes[i].ink, LV_SYMBOL_OK);
    lv_obj_center(themeChecks[i]);
    themeSwatches[i] = swatch;
  }
  lv_obj_t *caption = makeLabel(page, &lv_font_montserrat_12, kTextFaint, "COLOUR");
  lv_obj_set_style_text_letter_space(caption, 3, 0);
  lv_obj_align(caption, LV_ALIGN_CENTER, 0, -20);
  themeName = makeLabel(page, &font_title_24, kText, "");
  lv_obj_align(themeName, LV_ALIGN_CENTER, 0, 8);
}

lv_obj_t *makePill(lv_obj_t *parent, const char *icon, const char *text, lv_obj_t **iconOut,
                   lv_obj_t **labelOut) {
  lv_obj_t *b = makeCircleButton(parent, 48, kSurface, kSurfacePressed);
  lv_obj_set_width(b, 120);
  lv_obj_set_style_pad_column(b, 8, 0);
  lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_t *i = makeLabel(b, &lv_font_montserrat_20, kText, icon);
  lv_obj_t *l = makeLabel(b, &font_body_18, kText, text);
  if (iconOut) *iconOut = i;
  if (labelOut) *labelOut = l;
  return b;
}

// Control panel, pulled down from any page: standby, mute, brightness and
// every source. Picking a source closes it; so does swiping up or tapping the
// handle.
void buildPanel(lv_obj_t *panel) {
  lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);  // swallow touches meant for the page underneath
  // A line along its lower edge, seen while it slides over a page.
  lv_obj_set_style_border_side(panel, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_border_width(panel, 2, 0);
  lv_obj_set_style_border_color(panel, col(kTrack), 0);

  // The battery level, a bolt while on USB, or "CONTROLS" (see renderSupply).
  panelCaption = makeLabel(panel, &lv_font_montserrat_12, kTextFaint, "CONTROLS");
  lv_obj_set_style_text_letter_space(panelCaption, 3, 0);
  lv_obj_align(panelCaption, LV_ALIGN_CENTER, 0, -146);

  lv_obj_t *standbyBtn = makePill(panel, LV_SYMBOL_POWER, "Standby", nullptr, nullptr);
  lv_obj_align(standbyBtn, LV_ALIGN_CENTER, -64, -104);
  lv_obj_add_event_cb(
      standbyBtn,
      [](lv_event_t *) {
        kef::standby();
        pendingPanel = 0;
      },
      LV_EVENT_CLICKED, nullptr);

  panelMuteBtn = makePill(panel, LV_SYMBOL_VOLUME_MAX, "Mute", &panelMuteIcon, &panelMuteLabel);
  lv_obj_align(panelMuteBtn, LV_ALIGN_CENTER, 64, -104);
  lv_obj_add_event_cb(panelMuteBtn, [](lv_event_t *) { kef::setMuted(!shown.muted); }, LV_EVENT_CLICKED,
                      nullptr);

  // Screen brightness, applied live and saved once you let go.
  lv_obj_t *brightIcon = makeLabel(panel, &lv_font_montserrat_16, kTextDim, LV_SYMBOL_EYE_OPEN);
  lv_obj_align(brightIcon, LV_ALIGN_CENTER, -112, -50);
  brightSlider = lv_slider_create(panel);
  lv_obj_set_size(brightSlider, 190, 10);
  lv_obj_align(brightSlider, LV_ALIGN_CENTER, 14, -50);
  lv_slider_set_range(brightSlider, kMinBrightness, 255);
  lv_slider_set_value(brightSlider, brightness, LV_ANIM_OFF);
  lv_obj_set_ext_click_area(brightSlider, 16);
  lv_obj_set_style_bg_color(brightSlider, col(kTrack), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(brightSlider, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(brightSlider, col(kText), LV_PART_KNOB);
  lv_obj_set_style_pad_all(brightSlider, 6, LV_PART_KNOB);
  lv_obj_set_style_shadow_width(brightSlider, 0, LV_PART_KNOB);
  lv_obj_add_event_cb(
      brightSlider,
      [](lv_event_t *) {
        brightness = uint8_t(lv_slider_get_value(brightSlider));
        saveSettingsAtMs = millis() + 1000;
      },
      LV_EVENT_VALUE_CHANGED, nullptr);

  // Sources in two rows of three, in the same order as the Sources page.
  for (int i = 0; i < kSourceCount; ++i) {
    PanelSource &p = panelSources[i];
    p.btn = makeCircleButton(panel, 70, kSurface, kSurfacePressed);
    lv_obj_align(p.btn, LV_ALIGN_CENTER, (i % 3 - 1) * 84, i < 3 ? 6 : 84);
    p.iconLabel = makeLabel(p.btn, &lv_font_montserrat_20, kText, sourceButtons[i].icon);
    lv_obj_align(p.iconLabel, LV_ALIGN_CENTER, 0, -8);
    p.nameLabel = makeLabel(p.btn, &lv_font_montserrat_12, kTextDim, kef::sourceLabel(sourceButtons[i].source));
    lv_obj_align(p.nameLabel, LV_ALIGN_CENTER, 0, 16);
    lv_obj_add_event_cb(
        p.btn,
        [](lv_event_t *e) {
          kef::setSource(sourceButtons[int(intptr_t(lv_event_get_user_data(e)))].source);
          pendingPanel = 0;
        },
        LV_EVENT_CLICKED, (void *)intptr_t(i));
  }

  // Handle: a bar with a generous invisible tap area around it.
  lv_obj_t *handle = lv_button_create(panel);
  lv_obj_remove_style_all(handle);
  lv_obj_set_size(handle, 120, 30);
  lv_obj_align(handle, LV_ALIGN_CENTER, 0, 150);
  addHaptic(handle);
  lv_obj_add_event_cb(handle, [](lv_event_t *) { pendingPanel = 0; }, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *bar = lv_obj_create(handle);
  lv_obj_remove_style_all(bar);
  lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(bar, 44, 5);
  lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(bar, col(kTextFaint), 0);
  lv_obj_center(bar);
}

void buildPageDots() {
  lv_obj_t *row = dotRow = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(row);
  lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(row, LV_SIZE_CONTENT, 6);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(row, 6, 0);
  lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -18);  // clear of the player's progress ring
  for (auto &dot : dots) {
    dot = lv_obj_create(row);
    lv_obj_remove_style_all(dot);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(dot, 6, 6);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
  }
}

void buildOverlays() {
  // Volume toast, shown when the knob is turned away from the volume page.
  toast = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(toast);
  lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(toast, LV_SIZE_CONTENT, 36);
  lv_obj_set_style_radius(toast, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(toast, col(kSurfacePressed), 0);
  lv_obj_set_style_pad_hor(toast, 16, 0);
  lv_obj_set_style_pad_column(toast, 8, 0);
  lv_obj_set_flex_flow(toast, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(toast, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_align(toast, LV_ALIGN_TOP_MID, 0, 26);
  toastIcon = makeLabel(toast, &lv_font_montserrat_16, accent, LV_SYMBOL_VOLUME_MAX);
  toastLabel = makeLabel(toast, &lv_font_montserrat_20, kText, "--");
  lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);

  // Standby: one big wake button.
  standbyOverlay = makeOverlay();
  lv_obj_t *wake = makeCircleButton(standbyOverlay, 112, kSurface, kSurfacePressed);
  lv_obj_set_style_border_width(wake, 2, 0);
  lv_obj_set_style_border_color(wake, col(kTrack), 0);
  lv_obj_align(wake, LV_ALIGN_CENTER, 0, -22);
  wakeIcon = makeLabel(wake, &lv_font_montserrat_36, accent, LV_SYMBOL_POWER);
  lv_obj_center(wakeIcon);
  lv_obj_add_event_cb(wake, [](lv_event_t *) { kef::powerOn(); }, LV_EVENT_CLICKED, nullptr);
  lv_obj_align(makeLabel(standbyOverlay, &font_title_24, kText, "Standby"), LV_ALIGN_CENTER, 0, 62);
  standbyName = makeLabel(standbyOverlay, &font_small_14, kTextFaint);
  lv_obj_align(standbyName, LV_ALIGN_CENTER, 0, 90);
  lv_obj_t *hint = makeLabel(standbyOverlay, &font_small_14, kTextFaint, "Tap to wake");
  lv_obj_align(hint, LV_ALIGN_CENTER, 0, 114);
  lv_obj_add_flag(standbyOverlay, LV_OBJ_FLAG_HIDDEN);

  // Connecting: shown at boot and whenever Wi-Fi or the speaker drops out.
  connOverlay = makeOverlay();
  spinner = lv_spinner_create(connOverlay);
  lv_spinner_set_anim_params(spinner, 1100, 240);
  lv_obj_set_size(spinner, 54, 54);
  lv_obj_align(spinner, LV_ALIGN_CENTER, 0, -30);
  lv_obj_set_style_arc_width(spinner, 5, LV_PART_MAIN);
  lv_obj_set_style_arc_color(spinner, col(kTrack), LV_PART_MAIN);
  lv_obj_set_style_arc_width(spinner, 5, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(spinner, col(accent), LV_PART_INDICATOR);
  connTitle = makeLabel(connOverlay, &font_body_18, kText, "Starting");
  lv_obj_align(connTitle, LV_ALIGN_CENTER, 0, 30);
  connDetail = makeLabel(connOverlay, &font_small_14, kTextFaint);
  lv_obj_align(connDetail, LV_ALIGN_CENTER, 0, 54);

  // Firmware update over Wi-Fi: covers everything until the knob restarts.
  updateOverlay = makeOverlay();
  updateArc = lv_arc_create(updateOverlay);
  lv_obj_set_size(updateArc, 160, 160);
  lv_obj_align(updateArc, LV_ALIGN_CENTER, 0, -14);
  lv_arc_set_rotation(updateArc, 270);
  lv_arc_set_bg_angles(updateArc, 0, 360);
  lv_arc_set_range(updateArc, 0, 100);
  lv_obj_remove_style(updateArc, nullptr, LV_PART_KNOB);
  lv_obj_remove_flag(updateArc, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_arc_width(updateArc, 8, LV_PART_MAIN);
  lv_obj_set_style_arc_color(updateArc, col(kTrack), LV_PART_MAIN);
  lv_obj_set_style_arc_width(updateArc, 8, LV_PART_INDICATOR);
  updateLabel = makeLabel(updateOverlay, &font_title_24, kText);
  lv_obj_align(updateLabel, LV_ALIGN_CENTER, 0, -14);
  lv_obj_t *updateCaption = makeLabel(updateOverlay, &font_small_14, kTextFaint, "Updating firmware");
  lv_obj_align(updateCaption, LV_ALIGN_CENTER, 0, 96);
  lv_obj_add_flag(updateOverlay, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------------------
// Themes

void renderThemePage() {
  for (int i = 0; i < kThemeCount; ++i) {
    const bool selected = i == themeIndex;
    lv_obj_set_style_border_width(themeSwatches[i], selected ? 4 : 0, 0);
    setHidden(themeChecks[i], !selected);
  }
  setText(themeName, kThemes[themeIndex].name);
  lv_obj_set_style_text_color(themeName, col(accent), 0);
  markStale(kPageTheme);
}

// Recolours everything that uses the accent. `save` stores the choice in
// flash a second later (so spinning through colours writes it once).
void applyTheme(int index, bool save) {
  themeIndex = (index % kThemeCount + kThemeCount) % kThemeCount;
  accent = kThemes[themeIndex].accent;
  accentPressed = (accent >> 1) & 0x7F7F7F;
  onAccent = kThemes[themeIndex].ink;

  // Widgets styled once at build time.
  lv_obj_set_style_text_color(chipIcon, col(accent), 0);
  lv_obj_set_style_arc_color(progressArc, col(accent), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(playBtn, col(accent), 0);
  lv_obj_set_style_bg_color(playBtn, col(accentPressed), LV_STATE_PRESSED);
  lv_obj_set_style_text_color(playBtnIcon, col(onAccent), 0);
  lv_obj_set_style_text_color(toastIcon, col(accent), 0);
  lv_obj_set_style_text_color(wakeIcon, col(accent), 0);
  lv_obj_set_style_arc_color(spinner, col(accent), LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(updateArc, col(accent), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(brightSlider, col(accent), LV_PART_INDICATOR);

  // Widgets whose colour depends on state.
  renderVolume();
  renderSource();
  renderPlayer();
  renderDots(activePage);
  renderThemePage();
  for (int i = 0; i < kSnapCount; ++i) markStale(i);

  if (save) saveSettingsAtMs = millis() + 1000;
}

void loadSettings() {
  prefs.begin("kefknob", false);
  themeIndex = prefs.getUChar("theme", UI_DEFAULT_THEME);
  if (themeIndex >= kThemeCount) themeIndex = UI_DEFAULT_THEME;
  brightness = max(prefs.getUChar("bright", BACKLIGHT_ACTIVE), kMinBrightness);
}

void saveSettingsIfDue() {
  if (saveSettingsAtMs && int32_t(millis() - saveSettingsAtMs) >= 0) {
    saveSettingsAtMs = 0;
    prefs.putUChar("theme", uint8_t(themeIndex));
    prefs.putUChar("bright", brightness);
  }
}

// ---------------------------------------------------------------------------
// Power

// Rough charge left in a lithium cell. It's read while the knob draws current,
// so a full cell reads a little under its resting 4.2 V: 4.17 V counts as full.
int batteryPercent(float volts) {
  constexpr struct {
    float volts;
    int percent;
  } kCurve[] = {{3.30f, 0}, {3.50f, 10}, {3.60f, 20}, {3.70f, 40}, {3.75f, 50},
                {3.80f, 60}, {3.90f, 70}, {4.00f, 80}, {4.10f, 90}, {4.17f, 100}};
  if (volts <= kCurve[0].volts) return 0;
  for (size_t i = 1; i < sizeof(kCurve) / sizeof(kCurve[0]); ++i) {
    if (volts < kCurve[i].volts) {
      const float t = (volts - kCurve[i - 1].volts) / (kCurve[i].volts - kCurve[i - 1].volts);
      return kCurve[i - 1].percent + int(t * (kCurve[i].percent - kCurve[i - 1].percent));
    }
  }
  return 100;
}

// The panel's caption: the battery level on battery, a bolt on USB once a
// battery has been seen (the board can't tell whether it's still charging, or
// see the cell at all), and "CONTROLS" otherwise.
void renderSupply() {
  static bool batterySeen = prefs.getBool("battery", false);
  char text[32] = "CONTROLS";
  if (board::onBattery()) {
    if (!batterySeen) {
      batterySeen = true;
      prefs.putBool("battery", true);
    }
    const int pct = batteryPercent(board::batteryVolts());
    const char *icon = pct > 80   ? LV_SYMBOL_BATTERY_FULL
                       : pct > 55 ? LV_SYMBOL_BATTERY_3
                       : pct > 30 ? LV_SYMBOL_BATTERY_2
                       : pct > 10 ? LV_SYMBOL_BATTERY_1
                                  : LV_SYMBOL_BATTERY_EMPTY;
    snprintf(text, sizeof(text), "%s %d%%", icon, pct);
  } else if (batterySeen) {
    snprintf(text, sizeof(text), "%s CHARGING", LV_SYMBOL_CHARGE);
  }
  if (strcmp(lv_label_get_text(panelCaption), text) != 0) {
    lv_label_set_text(panelCaption, text);
    markStale(kPanel);
  }
}

// Dim, then screen off, then deep sleep, as the knob sits unused.
void managePower() {
  const uint32_t idle = lv_display_get_inactive_time(nullptr);
  const bool dim = idle > DIM_AFTER_MS;
  const bool off = SCREEN_OFF_AFTER_MS && idle > SCREEN_OFF_AFTER_MS;
  board::setBacklightTarget(off ? 0 : dim ? BACKLIGHT_DIM : brightness);
  if (dim) setPanel(false);
  if (SLEEP_AFTER_MS && idle > SLEEP_AFTER_MS && (SLEEP_ON_USB || board::onBattery())) board::deepSleep();
}

// ---------------------------------------------------------------------------
// Pages and slides

constexpr int kScreen = 360;

void setPage(Page page) {
  activePage = page;
  for (int i = 0; i < kPageCount; ++i) lv_obj_set_x(content[i], (i - page) * kScreen);
  renderDots(page);
  setHidden(toast, true);
}

// A swipe needs both pages as up-to-date images. The player's clock isn't
// tracked for staleness, so refresh it whenever music is playing.
bool readyToSlide(int a, int b) {
  for (int p : {a, b}) {
    const bool clockMoving = p == kPagePlayer && shown.playState == kef::PlayState::Playing;
    if ((snapStale[p] || clockMoving || !snap[p]) && !takeSnapshot(p)) return false;
  }
  return true;
}

// progress: 0 = `from` fully shown, kScreen = its neighbour in `dir` fully shown.
void drawSlide(Page from, int dir, int progress) {
  const uint32_t stride = snap[from]->header.stride;
  if (dir > 0) {
    board::slideFrame(reinterpret_cast<const uint16_t *>(snap[from]->data),
                      reinterpret_cast<const uint16_t *>(snap[from + 1]->data), stride, progress);
  } else {
    board::slideFrame(reinterpret_cast<const uint16_t *>(snap[from - 1]->data),
                      reinterpret_cast<const uint16_t *>(snap[from]->data), stride, kScreen - progress);
  }
}

// Eases from one progress value to another. Frames go out back to back (the
// panel's refresh can't be seen from here), each placed by elapsed time.
template <typename Draw>
void animate(int fromProgress, int toProgress, uint32_t durationMs, Draw draw) {
  const uint32_t start = millis();
  for (;;) {
    const float t = min(1.0f, float(millis() - start) / durationMs);
    const float eased = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);  // ease-out cubic
    draw(fromProgress + int((toProgress - fromProgress) * eased));
    if (t >= 1.0f) return;
  }
}

void animateSlide(Page from, int dir, int fromProgress, int toProgress, uint32_t durationMs) {
  animate(fromProgress, toProgress, durationMs, [&](int p) { drawSlide(from, dir, p); });
}

// progress: rows of the control panel showing, from 0 (closed) to kScreen (open).
void drawCover(int progress) {
  board::coverFrame(reinterpret_cast<const uint16_t *>(snap[activePage]->data),
                    reinterpret_cast<const uint16_t *>(snap[kPanel]->data), snap[kPanel]->header.stride,
                    progress);
}

void finishSlide(Page page) {
  setPage(page);
  board::endSlide();
  lv_display_trigger_activity(nullptr);
}

// Animated page change (the source chip). Jumps of more than one page
// happen without animation.
void slideToPage(Page target) {
  const int dir = target - activePage;
  if (dir == 0) return;
  if (abs(dir) != 1 || !readyToSlide(activePage, target)) {
    setPage(target);
    return;
  }
  animateSlide(activePage, dir, 0, kScreen, 260);
  finishSlide(target);
}

void setPanel(bool open) {
  if (open == panelOpen) return;
  panelOpen = open;
  lv_obj_set_y(content[kPanel], open ? 0 : -kScreen);
  setHidden(dotRow, open);
  setHidden(toast, true);
}

void finishPanel(bool open) {
  setPanel(open);
  board::endSlide();  // even if nothing changed, the slide drew over LVGL
  lv_display_trigger_activity(nullptr);
}

// Animated open/close (taps on the panel's buttons).
void slidePanel(bool open) {
  if (open == panelOpen) return;
  if (!readyToSlide(activePage, kPanel)) {
    setPanel(open);
    return;
  }
  animate(open ? 0 : kScreen, open ? kScreen : 0, 240, drawCover);
  finishPanel(open);
}

// Finger-driven swipe: once a horizontal drag is recognised, the swipe owns the
// touch and tracks the finger directly, then eases to whichever page it was
// thrown towards.
struct SwipeTracker {
  bool down = false;
  bool eligible = false;
  int16_t startX = 0, startY = 0;
} swipe;

bool overlayVisible() {
  return !lv_obj_has_flag(standbyOverlay, LV_OBJ_FLAG_HIDDEN) ||
         !lv_obj_has_flag(connOverlay, LV_OBJ_FLAG_HIDDEN);
}

bool swipeCanStartAt(int16_t x, int16_t y) {
  if (overlayVisible()) return false;
  if (activePage == kPageVolume && !panelOpen) {
    // Drags that start on the volume ring belong to the ring.
    const int dx = x - kScreen / 2, dy = y - kScreen / 2;
    if (dx * dx + dy * dy > 138 * 138) return false;
  }
  return true;
}

void trackSwipe(int dir) {
  const Page from = activePage;
  const Page to = Page(from + dir);
  if (!readyToSlide(from, to)) return;

  // Take the finger away from LVGL so whatever it pressed doesn't click.
  board::ignoreTouchUntilRelease();
  lv_indev_reset(nullptr, nullptr);

  int progress = 0;
  float velocity = 0;  // px per ms towards `to`
  uint32_t lastMs = millis();
  int16_t x, y;
  while (board::readTouchPoint(x, y)) {
    const int next = constrain((swipe.startX - x) * dir, 0, kScreen);
    const uint32_t now = millis();
    if (now > lastMs) velocity = 0.6f * velocity + 0.4f * float(next - progress) / (now - lastMs);
    lastMs = now;
    progress = next;
    drawSlide(from, dir, progress);
  }

  const bool commit = progress > kScreen / 3 || velocity > 0.4f;
  const int target = commit ? kScreen : 0;
  const uint32_t duration = 60 + uint32_t(abs(target - progress)) * 220 / kScreen;
  animateSlide(from, dir, progress, target, duration);
  finishSlide(commit ? to : from);
}

// Pull the control panel down (or push it back up) with the finger, then let
// it settle open or closed.
void trackPanel() {
  const bool opening = !panelOpen;
  if (!readyToSlide(activePage, kPanel)) return;

  board::ignoreTouchUntilRelease();
  lv_indev_reset(nullptr, nullptr);

  const int start = opening ? 0 : kScreen;
  int progress = start;
  float velocity = 0;  // px per ms, downwards
  uint32_t lastMs = millis();
  int16_t x, y;
  while (board::readTouchPoint(x, y)) {
    const int next = constrain(start + (y - swipe.startY), 0, kScreen);
    const uint32_t now = millis();
    if (now > lastMs) velocity = 0.6f * velocity + 0.4f * float(next - progress) / (now - lastMs);
    lastMs = now;
    progress = next;
    drawCover(progress);
  }

  const bool open = opening ? progress > kScreen / 3 || velocity > 0.4f
                            : progress > kScreen * 2 / 3 && velocity > -0.4f;
  const int target = open ? kScreen : 0;
  const uint32_t duration = 60 + uint32_t(abs(target - progress)) * 220 / kScreen;
  animate(progress, target, duration, drawCover);
  finishPanel(open);
}

void detectSwipe() {
  int16_t x, y;
  if (!board::lastTouch(x, y)) {
    swipe.down = false;
    return;
  }
  if (!swipe.down) {
    swipe = {true, swipeCanStartAt(x, y), x, y};
    return;
  }
  if (!swipe.eligible) return;
  const int dx = x - swipe.startX, dy = y - swipe.startY;
  if (abs(dy) > abs(dx)) {
    // Vertical: down opens the control panel, up closes it.
    if (abs(dy) < 20) return;
    swipe.eligible = false;
    if ((dy > 0) != panelOpen) trackPanel();
    return;
  }
  if (abs(dx) < 16) return;
  swipe.eligible = false;
  if (panelOpen) return;  // no page swipes under the panel
  const int dir = dx < 0 ? 1 : -1;  // finger moving left reveals the page to the right
  const int target = activePage + dir;
  if (target >= 0 && target < kPageCount) trackSwipe(dir);
}

}  // namespace

// ---------------------------------------------------------------------------
// Public

void begin() {
  for (bool &stale : snapStale) stale = true;
  loadSettings();
  lv_display_t *display = lv_display_get_default();
  lv_display_set_theme(display, lv_theme_default_init(display, col(accent), col(kTextDim), true,
                                                      &lv_font_montserrat_16));

  lv_obj_t *screen = lv_screen_active();
  lv_obj_set_style_bg_color(screen, col(kBg), 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
  lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

  for (int i = 0; i < kSnapCount; ++i) {
    // Opaque so its snapshot includes the background.
    content[i] = lv_obj_create(screen);
    lv_obj_remove_style_all(content[i]);
    lv_obj_set_size(content[i], LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(content[i], col(kBg), 0);
    lv_obj_set_style_bg_opa(content[i], LV_OPA_COVER, 0);
    lv_obj_remove_flag(content[i], LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(content[i], LV_OBJ_FLAG_SCROLLABLE);
  }

  buildSourcesPage(content[kPageSources]);
  buildVolumePage(content[kPageVolume]);
  buildPlayerPage(content[kPagePlayer]);
  buildThemePage(content[kPageTheme]);
  buildPanel(content[kPanel]);
  lv_obj_set_y(content[kPanel], -kScreen);  // closed: just above the screen
  buildPageDots();
  buildOverlays();

  applyTheme(themeIndex, false);
  renderSupply();
  setPage(kPageVolume);
}

void applyState(const kef::State &s) {
  const bool first = !haveState;
  const kef::State prev = shown;
  shown = s;
  haveState = true;

  // Someone used the KEF app/remote: light the screen so the change is visible.
  if (!first && s.externalRevision != prev.externalRevision) {
    lv_display_trigger_activity(nullptr);
    if (s.volume != prev.volume || s.muted != prev.muted) showToast();
  }

  if (first || s.volume != prev.volume || s.muted != prev.muted) renderVolume();
  if (first || s.source != prev.source || s.poweredOn != prev.poweredOn) renderSource();
  if (first || s.source != prev.source || s.playState != prev.playState ||
      s.canPlayPause != prev.canPlayPause || s.canSkip != prev.canSkip ||
      strcmp(s.title, prev.title) || strcmp(s.artist, prev.artist) || strcmp(s.album, prev.album))
    renderPlayer();
  if (first || strcmp(s.artUrl, prev.artUrl)) art::request(s.artUrl);
  renderProgress();
  renderOverlays();

  if (wakeSteps && s.wifiConnected && s.reachable) {
    if (s.poweredOn && millis() < kWakeStepsWindowMs) {
      Serial.printf("[ui] applying %d knob steps from waking up\n", wakeSteps);
      kef::setVolume(constrain(s.volume + wakeSteps, 0, s.maxVolume));
    }
    wakeSteps = 0;
  }
}

// The knob only turns: volume on most pages, a live colour preview on the
// Colour page. Everything else is a tap or a swipe.
void handleInput(const board::InputEvent &input) {
  lv_display_trigger_activity(nullptr);
  const int direction = input.type == board::Input::RotateCw ? 1 : -1;
  const bool connected = haveState && shown.wifiConnected && shown.reachable;
  if (!connected && board::wokeFromSleep() && millis() < kWakeStepsWindowMs) {
    wakeSteps += direction;  // applied in applyState() once connected
    return;
  }
  if (!connected || !shown.poweredOn) return;

  if (activePage == kPageTheme && !panelOpen) {
    board::detent();
    applyTheme(themeIndex + direction, true);  // saved once you stop
  } else
    changeVolume(direction, input.timeMs);
}

void tick() {
  static uint32_t lastProgressMs = 0;
  static uint32_t lastSupplyMs = 0;
  const uint32_t now = millis();

  if (now - lastProgressMs >= 250) {
    lastProgressMs = now;
    if (haveState && !board::isScreenOff()) renderProgress();
  }
  if (toastHideAt && int32_t(now - toastHideAt) >= 0) {
    toastHideAt = 0;
    setHidden(toast, true);
  }
  if (pendingPage >= 0) {
    const Page target = Page(pendingPage);
    pendingPage = -1;
    slideToPage(target);
  }
  if (pendingPanel >= 0) {
    const bool open = pendingPanel;
    pendingPanel = -1;
    slidePanel(open);
  }
  if (updateHideAt && int32_t(now - updateHideAt) >= 0) {
    updateHideAt = 0;
    setHidden(updateOverlay, true);
  }
  const uint16_t *artPixels;
  if (art::takeUpdate(artPixels)) showArt(artPixels);
  detectSwipe();
  refreshSnapshots();
  saveSettingsIfDue();
  if (now - lastSupplyMs >= 5000) {
    lastSupplyMs = now;
    renderSupply();
  }
  managePower();
}

// Called from inside ArduinoOTA's handler, so it draws the frame itself.
void showUpdate(int percent) {
  setHidden(updateOverlay, false);
  updateHideAt = 0;
  lv_arc_set_value(updateArc, percent);
  char text[8];
  snprintf(text, sizeof(text), "%d%%", percent);
  setText(updateLabel, text);
  lv_display_trigger_activity(nullptr);
  board::setBacklightTarget(brightness);
  board::poll();
  lv_timer_handler();
}

void endUpdate(bool ok) {
  setText(updateLabel, ok ? "Restarting" : "Failed");
  if (!ok) updateHideAt = millis() + 3000;
  lv_timer_handler();
}

}  // namespace ui
