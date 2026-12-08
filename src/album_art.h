// Album art for the Now Playing page. A task on core 0 downloads the cover
// the speaker reports (JPEG, over HTTP or HTTPS), then crops, scales and
// darkens it into a 360x360 RGB565 background for the UI.
#pragma once

#include <Arduino.h>

namespace art {

constexpr int kSize = 360;

void begin();

// The cover to show; "" for none. Cheap to call with the same URL again.
void request(const char *url);

// True when the picture to show has changed since the last call. `pixels` is
// then the new kSize x kSize image, or nullptr for none. It stays valid until
// the next call that returns true.
bool takeUpdate(const uint16_t *&pixels);

}  // namespace art
