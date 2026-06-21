// ESP32-WROVER-E + OV2640 -> UDP JPEG streamer
// Target: Freenove-style ESP32-WROVER CAM pinout
//
// Reads full-frame on-chip JPEG and blasts it to the PC over UDP in MTU-sized
// chunks. receiver.py reassembles it and re-serves MJPEG for ETVR, which crops
// its own ROI. No on-device crop on purpose: cropping needs raw pixels, and raw
// readout is bus-limited (~2.5 MB/s) which caps fps hard. On-chip JPEG keeps us
// at ~60fps with full detail.
//
// Arduino IDE: Board "ESP32 Wrover Module", PSRAM Enabled, 240MHz, 921600 upload.

#include <WiFi.h>
#include <WiFiUdp.h>
#include "esp_camera.h"

// ====== CONFIG ======
static const char*    WIFI_SSID = "calirko";
static const char*    WIFI_PASS = "2db018dd";
static const IPAddress STREAM_TARGET(192, 168, 1, 22); // desktop IP (verify with ipconfig)
static const uint16_t STREAM_PORT = 5005;

// Bigger frame = more detail for ETVR's crop, but fewer fps. QVGA holds ~60fps;
// try CIF/SVGA if you want more pixels and can accept a lower rate.
static const framesize_t FRAME_SIZE   = FRAMESIZE_QVGA; // 320x240
static const int         JPEG_QUALITY = 12;             // 0-63, lower = better/larger
static const int         TARGET_FPS   = 50;             // cap capture rate for steady frametimes
// ====================

// Freenove ESP32-WROVER CAM pin map
#define PWDN_GPIO_NUM   -1
#define RESET_GPIO_NUM  -1
#define XCLK_GPIO_NUM   21
#define SIOD_GPIO_NUM   26
#define SIOC_GPIO_NUM   27
#define Y9_GPIO_NUM     35
#define Y8_GPIO_NUM     34
#define Y7_GPIO_NUM     39
#define Y6_GPIO_NUM     36
#define Y5_GPIO_NUM     19
#define Y4_GPIO_NUM     18
#define Y3_GPIO_NUM      5
#define Y2_GPIO_NUM      4
#define VSYNC_GPIO_NUM  25
#define HREF_GPIO_NUM   23
#define PCLK_GPIO_NUM   22

static const size_t   CHUNK_PAYLOAD  = 1400; // keep UDP payload under typical MTU
static const uint32_t CHUNK_DELAY_US = 200;  // let lwIP's TX queue drain; raise if failed= climbs
static const uint32_t FRAME_INTERVAL_US = 1000000UL / TARGET_FPS; // pacing period for TARGET_FPS

struct __attribute__((packed)) ChunkHeader {
  uint32_t frame_id;
  uint16_t chunk_idx;
  uint16_t chunk_total;
};

static WiFiUDP  udp;
static uint32_t g_frame_id = 0;
static uint32_t g_sent = 0, g_failed = 0;

static void initCamera() {
  camera_config_t cfg = {};
  cfg.ledc_channel = LEDC_CHANNEL_0;
  cfg.ledc_timer   = LEDC_TIMER_0;
  cfg.pin_d0 = Y2_GPIO_NUM;
  cfg.pin_d1 = Y3_GPIO_NUM;
  cfg.pin_d2 = Y4_GPIO_NUM;
  cfg.pin_d3 = Y5_GPIO_NUM;
  cfg.pin_d4 = Y6_GPIO_NUM;
  cfg.pin_d5 = Y7_GPIO_NUM;
  cfg.pin_d6 = Y8_GPIO_NUM;
  cfg.pin_d7 = Y9_GPIO_NUM;
  cfg.pin_xclk     = XCLK_GPIO_NUM;
  cfg.pin_pclk     = PCLK_GPIO_NUM;
  cfg.pin_vsync    = VSYNC_GPIO_NUM;
  cfg.pin_href     = HREF_GPIO_NUM;
  cfg.pin_sccb_sda = SIOD_GPIO_NUM;
  cfg.pin_sccb_scl = SIOC_GPIO_NUM;
  cfg.pin_pwdn     = PWDN_GPIO_NUM;
  cfg.pin_reset    = RESET_GPIO_NUM;
  cfg.xclk_freq_hz = 20000000;
  cfg.pixel_format = PIXFORMAT_JPEG;
  cfg.frame_size   = FRAME_SIZE;
  cfg.jpeg_quality = JPEG_QUALITY;
  cfg.fb_count     = 2;                  // double-buffer: DMA fills next while we send current
  cfg.fb_location  = CAMERA_FB_IN_PSRAM;
  cfg.grab_mode    = CAMERA_GRAB_LATEST; // always hand us the freshest frame (low latency)

  esp_err_t err = esp_camera_init(&cfg);
  if (err != ESP_OK) {
    Serial.printf("camera init failed 0x%x\n", err);
    while (true) delay(1000);
  }
  sensor_t* s = esp_camera_sensor_get();
  if (s) {
    // ETVR lights the eye with IR, so color carries no signal -- and under an
    // IR-pass filter the Bayer dyes leak unevenly, producing false-color chroma
    // noise. set_special_effect(2)=grayscale forces the sensor to output flat
    // chroma BEFORE the hardware JPEG encoder, so we stay in fast JPEG mode
    // (60fps) but the frame is effectively monochrome: cleaner and a bit smaller.
    s->set_special_effect(s, 2);   // 2 = grayscale
    s->set_whitebal(s, 0);         // AWB is meaningless once chroma is gone
    s->set_exposure_ctrl(s, 1);
    s->set_gain_ctrl(s, 1);
  }
}

static void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);              // critical for latency
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
    Serial.print('.');
  }
  Serial.printf("\nIP: %s  ->  %s:%u\n",
                WiFi.localIP().toString().c_str(),
                STREAM_TARGET.toString().c_str(), STREAM_PORT);
}

// Non-blocking: returns false (and periodically re-kicks WiFi) while the link is down.
static bool ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return true;
  static uint32_t lastKick = 0;
  uint32_t now = millis();
  if (now - lastKick >= 5000) {
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    lastKick = now;
  }
  return false;
}

static void sendFrame(const uint8_t* buf, size_t len) {
  const uint16_t total = (uint16_t)((len + CHUNK_PAYLOAD - 1) / CHUNK_PAYLOAD);
  ChunkHeader hdr;
  hdr.frame_id    = g_frame_id++;
  hdr.chunk_total = total;
  for (uint16_t i = 0; i < total; ++i) {
    const size_t off = (size_t)i * CHUNK_PAYLOAD;
    const size_t n   = (len - off) > CHUNK_PAYLOAD ? CHUNK_PAYLOAD : (len - off);
    hdr.chunk_idx = i;
    bool ok = udp.beginPacket(STREAM_TARGET, STREAM_PORT);
    if (ok) {
      udp.write((const uint8_t*)&hdr, sizeof(hdr));
      udp.write(buf + off, n);
      ok = udp.endPacket();
    }
    if (ok) g_sent++; else g_failed++;
    if (CHUNK_DELAY_US) delayMicroseconds(CHUNK_DELAY_US);
  }
}

void setup() {
  Serial.begin(115200);
  setCpuFrequencyMhz(240);
  Serial.println("\nESP32 UDP camera (JPEG)");
  initCamera();
  connectWiFi();
}

void loop() {
  if (!ensureWiFi()) {
    delay(100);
    return;
  }

  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("fb get failed");
    delay(10);
    return;
  }
  sendFrame(fb->buf, fb->len);
  esp_camera_fb_return(fb);

  // ~2s fps/health report
  static uint32_t last = 0, count = 0;
  count++;
  uint32_t now = millis();
  if (now - last >= 2000) {
    Serial.printf("%.1f fps  sent=%lu failed=%lu\n",
                  count * 1000.0f / (now - last),
                  (unsigned long)g_sent, (unsigned long)g_failed);
    count = 0; g_sent = 0; g_failed = 0; last = now;
  }

  // Pace to TARGET_FPS for steady frametimes (the sensor sometimes runs faster).
  // GRAB_LATEST means the next fb_get still returns the freshest frame, so this
  // throttles the rate without adding staleness.
  static uint32_t next_us = micros();
  next_us += FRAME_INTERVAL_US;
  int32_t wait = (int32_t)(next_us - micros());
  if (wait > 0) {
    if (wait > 1000) delay(wait / 1000);
    delayMicroseconds(wait % 1000);
  } else {
    next_us = micros();  // fell behind; resync the clock
  }
}
