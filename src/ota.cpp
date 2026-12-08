#include "ota.h"

#include <ArduinoOTA.h>
#include <WiFi.h>

#include "config.h"
#include "ui.h"

namespace ota {
namespace {

bool started = false;
int shownPercent = -1;

void start() {
  ArduinoOTA.setHostname("kef-remote");  // same name the knob gives the router
#ifdef OTA_PASSWORD
  ArduinoOTA.setPassword(OTA_PASSWORD);
#endif
  ArduinoOTA.onStart([] {
    Serial.println("[ota] update started");
    shownPercent = 0;
    ui::showUpdate(0);
  });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    const int percent = total ? int(uint64_t(done) * 100 / total) : 0;
    if (percent == shownPercent) return;
    shownPercent = percent;
    ui::showUpdate(percent);
  });
  ArduinoOTA.onEnd([] {
    Serial.println("[ota] done, restarting");
    ui::endUpdate(true);
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("[ota] failed (error %u)\n", unsigned(error));
    ui::endUpdate(false);
  });
  ArduinoOTA.begin();
  Serial.printf("[ota] ready: kef-remote.local (%s)\n", WiFi.localIP().toString().c_str());
}

}  // namespace

void poll() {
  if (!started) {
    if (WiFi.status() != WL_CONNECTED) return;
    start();
    started = true;
  }
  ArduinoOTA.handle();
}

}  // namespace ota
