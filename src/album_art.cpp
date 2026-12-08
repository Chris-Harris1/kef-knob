#include "album_art.h"

#include <HTTPClient.h>
#include <JPEGDEC.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "config.h"
#include "kef_client.h"

namespace art {
namespace {

constexpr size_t kMaxDownload = 1024 * 1024;  // covers are usually 50-300 KB
constexpr int kMaxDecodedSide = 1200;         // after JPEG scaling; bounds the scratch buffer
constexpr uint32_t kDarken = 100;             // of 256: keeps text on top readable

SemaphoreHandle_t mutex;
TaskHandle_t task;

// Two screen-sized images: the UI shows one while the task fills the other.
uint16_t *images[2];
int shownIndex = -1;  // owned by the UI until takeUpdate() hands over another
int readyIndex = -1;  // decoded and waiting for the UI
bool clearPending = false;

String wantedUrl;  // guarded by mutex
String loadedUrl;  // task only

struct Lock {
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

// A Stream that appends to a PSRAM buffer, for HTTPClient::writeToStream
// (which also undoes chunked transfer encoding).
class Sink : public Stream {
 public:
  uint8_t *data = nullptr;
  size_t length = 0;
  bool overflow = false;

  explicit Sink(size_t capacity) : capacity_(capacity) {
    data = static_cast<uint8_t *>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM));
  }
  ~Sink() { free(data); }

  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t *buf, size_t size) override {
    if (!data || length + size > capacity_) {
      overflow = true;
      return 0;
    }
    memcpy(data + length, buf, size);
    length += size;
    return size;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

 private:
  size_t capacity_;
};

// The speaker sometimes reports artwork it serves itself as a bare path.
String absoluteUrl(const String &url) {
  if (url.startsWith("/")) return "http://" + kef::host() + url;
  return url;
}

bool download(const String &url, Sink &sink) {
  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure secure;
  secure.setInsecure();  // it's only a picture
  const bool https = url.startsWith("https://");
  if (!http.begin(https ? static_cast<WiFiClient &>(secure) : plain, url)) return false;
  http.setConnectTimeout(5000);
  http.setTimeout(8000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  const int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("[art] HTTP %d for %s\n", code, url.c_str());
    http.end();
    return false;
  }
  const int written = http.writeToStream(&sink);
  http.end();
  if (written <= 0 || sink.overflow) {
    Serial.printf("[art] download failed (%d bytes%s)\n", written, sink.overflow ? ", too big" : "");
    return false;
  }
  return true;
}

// Decoded (possibly scaled-down) picture before cropping to the screen.
struct Scratch {
  uint16_t *pixels;
  int width, height;
};

int drawBlock(JPEGDRAW *block) {
  auto *s = static_cast<Scratch *>(block->pUser);
  // Blocks are whole MCUs, so they can run past the picture's edge.
  const int w = min(block->iWidth, s->width - block->x);
  for (int row = 0; row < block->iHeight && block->y + row < s->height; ++row) {
    memcpy(s->pixels + (block->y + row) * s->width + block->x, block->pPixels + row * block->iWidth,
           w * sizeof(uint16_t));
  }
  return 1;
}

// Crops the middle square, scales it to the screen (nearest pixel: it's a
// darkened background) and darkens it.
void fitToScreen(const Scratch &s, uint16_t *out) {
  const int side = min(s.width, s.height);
  const int ox = (s.width - side) / 2, oy = (s.height - side) / 2;
  for (int y = 0; y < kSize; ++y) {
    const uint16_t *src = s.pixels + (oy + y * side / kSize) * s.width + ox;
    for (int x = 0; x < kSize; ++x) {
      const uint16_t p = src[x * side / kSize];
      const uint32_t r = ((p >> 11) & 0x1F) * kDarken >> 8;
      const uint32_t g = ((p >> 5) & 0x3F) * kDarken >> 8;
      const uint32_t b = (p & 0x1F) * kDarken >> 8;
      *out++ = uint16_t((r << 11) | (g << 5) | b);
    }
  }
}

bool decode(const Sink &jpg, uint16_t *out) {
  static JPEGDEC *jpeg = new JPEGDEC;  // large; lands in PSRAM
  if (!jpeg->openRAM(jpg.data, int(jpg.length), drawBlock)) {
    Serial.printf("[art] not a JPEG this decoder can read (error %d)\n", jpeg->getLastError());
    return false;
  }
  jpeg->setPixelType(RGB565_LITTLE_ENDIAN);
  const int w = jpeg->getWidth(), h = jpeg->getHeight();

  // Let the decoder shrink big covers (by 2, 4 or 8) while keeping them at
  // least screen-sized.
  int scale = 1;
  while (scale < 8 && min(w, h) / (scale * 2) >= kSize) scale *= 2;
  const int flag = scale == 8 ? JPEG_SCALE_EIGHTH : scale == 4 ? JPEG_SCALE_QUARTER : scale == 2 ? JPEG_SCALE_HALF : 0;
  Scratch s{nullptr, (w + scale - 1) / scale, (h + scale - 1) / scale};
  if (s.width > kMaxDecodedSide || s.height > kMaxDecodedSide || s.width < 16 || s.height < 16) {
    Serial.printf("[art] unusual size %dx%d\n", w, h);
    jpeg->close();
    return false;
  }
  s.pixels = static_cast<uint16_t *>(heap_caps_calloc(s.width * s.height, sizeof(uint16_t), MALLOC_CAP_SPIRAM));
  if (!s.pixels) {
    jpeg->close();
    return false;
  }
  jpeg->setUserPointer(&s);
  const bool ok = jpeg->decode(0, 0, flag) == 1;
  jpeg->close();
  if (ok) fitToScreen(s, out);
  free(s.pixels);
  if (!ok) Serial.printf("[art] decode failed (error %d)\n", jpeg->getLastError());
  return ok;
}

void load(const String &url) {
  if (WiFi.status() != WL_CONNECTED) return;
  const uint32_t startMs = millis();
  Sink jpg(kMaxDownload);
  if (!download(absoluteUrl(url), jpg)) return;

  int target;
  {
    Lock lock;
    target = shownIndex == 0 ? 1 : 0;
    if (readyIndex == target) readyIndex = -1;  // superseded before the UI took it
  }
  if (!decode(jpg, images[target])) return;

  Lock lock;
  if (wantedUrl != url) return;  // the track changed while we worked
  readyIndex = target;
  clearPending = false;
  Serial.printf("[art] %u KB cover ready in %lu ms\n", unsigned(jpg.length / 1024),
                (unsigned long)(millis() - startMs));
}

void artTask(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
      String url;
      {
        Lock lock;
        url = wantedUrl;
      }
      if (url == loadedUrl) break;
      loadedUrl = url;  // tried once per URL; a failure just leaves no picture
      if (!url.isEmpty()) load(url);
    }
  }
}

}  // namespace

void begin() {
  mutex = xSemaphoreCreateMutex();
  for (auto &image : images)
    image = static_cast<uint16_t *>(heap_caps_malloc(kSize * kSize * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
  xTaskCreatePinnedToCore(artTask, "art", 10240, nullptr, 1, &task, 0);
}

void request(const char *url) {
  {
    Lock lock;
    if (wantedUrl == url) return;
    wantedUrl = url;
    // Take the old picture down straight away rather than leave it under a
    // different track while the new one loads.
    readyIndex = -1;
    clearPending = true;
  }
  xTaskNotifyGive(task);
}

bool takeUpdate(const uint16_t *&pixels) {
  Lock lock;
  if (readyIndex >= 0) {
    shownIndex = readyIndex;
    readyIndex = -1;
    pixels = images[shownIndex];
    return true;
  }
  if (clearPending) {
    clearPending = false;
    shownIndex = -1;
    pixels = nullptr;
    return true;
  }
  return false;
}

}  // namespace art
