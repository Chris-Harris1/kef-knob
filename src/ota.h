// Firmware updates over Wi-Fi (ArduinoOTA), as kef-remote.local.
// Upload with: pio run -e ota -t upload
#pragma once

namespace ota {

// Starts listening once Wi-Fi is up, then handles update requests. Call every
// loop(); while an update runs it blocks and draws its own progress screen.
void poll();

}  // namespace ota
