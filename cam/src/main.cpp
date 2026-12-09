// =============================================================================
//  Green Guardian – tent camera + hub (AI-Thinker ESP32-CAM, OV2640, external antenna)
//  Runs WiFi, the web dashboard, 48 h history, alerts and the Telegram bot.
//  The sensor ESP32 (src/) sends its readings every 2 s via ESP-NOW (gg_now.h).
//  Full-resolution stills on demand, daily Telegram photo (also stored on the SD
//  card). WiFi / Telegram / OTA settings come from ../include/config.h.
// =============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <FS.h>
#include <SD_MMC.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_core_dump.h>
#include <esp_spi_flash.h>
#include <lwip/sockets.h>
#include <errno.h>
#include <LittleFS.h>
#include <deque>
#include <new>
#include <stdarg.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <time.h>

#include "config.h"
#include "cam_link.h"
#include "gg_now.h"
#include "gg_restart.h"
#include "gg_ota.h"
#include "gg_build.h"
#include "webpage.h"

// ----------------------------------------------------------------------------
//  AI-Thinker ESP32-CAM pin map
// ----------------------------------------------------------------------------
#define PWDN_GPIO_NUM   32
#define RESET_GPIO_NUM  -1
#define XCLK_GPIO_NUM    0
#define SIOD_GPIO_NUM   26
#define SIOC_GPIO_NUM   27
#define Y9_GPIO_NUM     35
#define Y8_GPIO_NUM     34
#define Y7_GPIO_NUM     39
#define Y6_GPIO_NUM     36
#define Y5_GPIO_NUM     21
#define Y4_GPIO_NUM     19
#define Y3_GPIO_NUM     18
#define Y2_GPIO_NUM      5
#define VSYNC_GPIO_NUM  25
#define HREF_GPIO_NUM   23
#define PCLK_GPIO_NUM   22
#define PIN_FLASH_LED    4   // white LED – always off (light in the dark period stresses the plants)
#define PIN_STATUS_LED  33   // small red LED on the back, active low

WebServer server(80);
Preferences prefs;

// ----------------------------------------------------------------------------
//  State
// ----------------------------------------------------------------------------
struct Shot {
  uint8_t *buf = nullptr;   // copy of the last JPEG (PSRAM)
  size_t len = 0, cap = 0;
  uint16_t w = 0, h = 0;
  time_t t = 0;             // wall clock of the capture (0 = no time sync yet)
  uint32_t ms = 0;          // millis() of the capture
} shot;

bool camOk = false;
const char *sensorName = "none";
uint32_t captureFails = 0;
int jpegQ = CAM_JPEG_QUALITY;   // JPEG quality number in use (see capture())
// The driver keeps one JPEG frame in a buffer of width * height / 5 bytes (384,000 at 1600x1200)
// and needs one 16 KB DMA chunk of room at the end. A bigger frame is dropped, so the quality
// number adapts: tune.quality is the best one allowed, one step coarser while frames are too big.
constexpr size_t JPEG_FB_LIMIT = 1600UL * 1200UL / 5 - 16384;
uint32_t qualitySteps = 0;      // how often a frame was too big for the buffer (diagnostics)
int lastFbPct = 0;              // size of the last frame in % of JPEG_FB_LIMIT

// Picture tuning: sensor settings that can be changed while the camera runs
// (/api/tune or the camera's own web page). Stored in flash, survive restarts and updates.
struct Tune {
  int brightness = 0;    // -2..2
  int contrast = 0;      // -2..2
  int saturation = 0;    // -2..2
  int ae_level = 0;      // -2..2  exposure target (darker .. brighter)
  int aec2 = 0;          // 0/1    the sensor's second auto-exposure algorithm
  int gainceiling = 0;   // 0..6   maximum analog gain 2x..128x (low = less noise, needs light)
  int sharpness = -1;    // -1 = leave the sensor default, 0..6 = manual (higher = sharper), 7 = automatic
  int quality = CAM_JPEG_QUALITY;   // 0..63, lower = better
} tune;
int settleFrames = 0;    // extra frames to drop after a settings change (exposure has to settle)

bool sdOk = false;
uint32_t sdSaved = 0;        // photos written since boot
String sdLastFile;

volatile bool tgRequested = false;   // set by /api/telegram-photo, served in loop()
int lastPhotoKey = 0;                // year*1000 + yday of the last daily photo
int photoTryKey = 0, photoTries = 0; // retry limiter for the daily photo
uint32_t photoTryMs = 0;
time_t tgLastOk = 0;
char tgLastResult[80] = "nothing sent yet";   // photo result (guarded by tgMux)

// ----------------------------------------------------------------------------
//  Helpers
// ----------------------------------------------------------------------------
bool timeValid() { return time(nullptr) > 1700000000; }

// Loop watchdog: reboots if loop() hangs (camera driver, TLS, SD). Generous, because a
// Telegram upload over a bad link legitimately takes a while; it is fed during long jobs.
constexpr uint32_t WDT_TIMEOUT_S = 90;
bool wdtOn = false;
void feedWdt() { if (wdtOn) esp_task_wdt_reset(); }
void wdtPause()  { if (wdtOn) { esp_task_wdt_delete(NULL); wdtOn = false; } }
void wdtResume() { if (!wdtOn) { esp_task_wdt_add(NULL); wdtOn = true; } }
bool tgEnabled() { return strlen(TELEGRAM_BOT_TOKEN) > 10 && strlen(TELEGRAM_CHAT_ID) > 0; }

String timeStr(time_t t, const char *format) {
  if (t < 1700000000) return "";
  struct tm lt;
  localtime_r(&t, &lt);
  char b[32];
  strftime(b, sizeof(b), format, &lt);
  return b;
}

const char *resetReasonText() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_SW:        return "software restart";
    case ESP_RST_PANIC:     return "crash (panic)";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "watchdog";
    case ESP_RST_BROWNOUT:  return "brownout (power supply!)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_EXT:       return "reset pin";
    default:                return "unknown";
  }
}

// ----------------------------------------------------------------------------
//  Event log: the last EV_N notable events (restarts, outages, errors) for /events, the
//  dashboard and the Telegram command /log. Kept in flash (/events.bin), so it survives
//  restarts and power cuts. Thread-safe: the Telegram task logs too.
// ----------------------------------------------------------------------------
struct GgEvent { uint32_t t; uint32_t up; char text[56]; };
constexpr int EV_N = 48;
constexpr uint32_t EV_MAGIC = 0x47474532;    // "GGE2"
GgEvent evRing[EV_N];
int evHead = 0, evCount = 0;
int evThisRun = 0;                // events logged since this start (their uptime belongs to it)
volatile bool evDirty = false;
GgEvent evCopy[EV_N];             // scratch copy for loop() (save, /events, /log)
portMUX_TYPE evMux = portMUX_INITIALIZER_UNLOCKED;
extern bool fsOk;

void logEvent(const char *fmt, ...) {
  GgEvent e;
  e.t = timeValid() ? (uint32_t)time(nullptr) : 0;
  e.up = millis() / 1000;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(e.text, sizeof(e.text), fmt, ap);
  va_end(ap);
  Serial.printf("[event] %s\n", e.text);
  portENTER_CRITICAL(&evMux);
  evRing[evHead] = e;
  evHead = (evHead + 1) % EV_N;
  if (evCount < EV_N) evCount++;
  if (evThisRun < EV_N) evThisRun++;
  evDirty = true;
  portEXIT_CRITICAL(&evMux);
}

// Copy of the log, newest first. Returns the number of events.
int eventsCopy(GgEvent *out, int max) {
  portENTER_CRITICAL(&evMux);
  int n = min(evCount, max);
  for (int i = 0; i < n; i++) out[i] = evRing[(evHead - 1 - i + EV_N) % EV_N];
  portEXIT_CRITICAL(&evMux);
  return n;
}

// Events from before the clock was set get their real time once NTP has answered.
void eventsFixTimes() {
  uint32_t now = time(nullptr), up = millis() / 1000;
  portENTER_CRITICAL(&evMux);
  for (int i = 0; i < evThisRun && i < evCount; i++) {
    GgEvent &e = evRing[(evHead - 1 - i + EV_N) % EV_N];
    if (!e.t && e.up <= up) e.t = now - (up - e.up);
  }
  evDirty = true;
  portEXIT_CRITICAL(&evMux);
}

void saveEvents() {
  if (!fsOk) return;
  uint32_t hdr[3];
  portENTER_CRITICAL(&evMux);
  memcpy(evCopy, evRing, sizeof(evCopy));
  hdr[0] = EV_MAGIC;
  hdr[1] = evHead;
  hdr[2] = evCount;
  evDirty = false;
  portEXIT_CRITICAL(&evMux);
  File f = LittleFS.open("/events.tmp", "w");
  if (!f) return;
  bool ok = f.write((const uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr) &&
            f.write((const uint8_t *)evCopy, sizeof(evCopy)) == sizeof(evCopy);
  f.close();
  if (ok) LittleFS.rename("/events.tmp", "/events.bin");   // replaces the old file atomically
}

void loadEvents() {
  if (!fsOk) return;
  File f = LittleFS.open(LittleFS.exists("/events.bin") ? "/events.bin" : "/events.tmp", "r");
  if (!f) return;
  uint32_t hdr[3];
  if (f.size() == sizeof(hdr) + sizeof(evRing) && f.read((uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr) &&
      hdr[0] == EV_MAGIC && hdr[1] < (uint32_t)EV_N && hdr[2] <= (uint32_t)EV_N &&
      f.read((uint8_t *)evRing, sizeof(evRing)) == sizeof(evRing)) {
    evHead = hdr[1];
    evCount = hdr[2];
    for (auto &e : evRing) e.text[sizeof(e.text) - 1] = 0;
  } else {
    evHead = evCount = 0;
  }
  f.close();
}

// "08.12. 01:23 text" lines, newest first (Telegram /log, HTML-escaped)
String eventsText(int max) {
  GgEvent *copy = evCopy;
  int n = eventsCopy(copy, min(max, EV_N));
  String s;
  for (int i = 0; i < n; i++) {
    String line = copy[i].t ? timeStr(copy[i].t, "%d.%m. %H:%M") : String("+") + copy[i].up + " s";
    String text = copy[i].text;
    text.replace("&", "&amp;");
    text.replace("<", "&lt;");
    text.replace(">", "&gt;");
    s += line + "  " + text + "\n";
  }
  return s;
}

// ----------------------------------------------------------------------------
//  Camera
// ----------------------------------------------------------------------------
bool initCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM;  c.pin_d1 = Y3_GPIO_NUM;  c.pin_d2 = Y4_GPIO_NUM;  c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM;  c.pin_d5 = Y7_GPIO_NUM;  c.pin_d6 = Y8_GPIO_NUM;  c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM;
  c.pin_pclk = PCLK_GPIO_NUM;
  c.pin_vsync = VSYNC_GPIO_NUM;
  c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM;
  c.pin_sccb_scl = SIOC_GPIO_NUM;
  c.pin_pwdn = PWDN_GPIO_NUM;
  c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
  c.fb_count = 1;
  if (psramFound()) {
    c.frame_size = FRAMESIZE_UXGA;        // 1600x1200 = full OV2640 resolution
    c.jpeg_quality = CAM_JPEG_QUALITY;
    c.fb_location = CAMERA_FB_IN_PSRAM;
  } else {                                // no PSRAM: the big frame does not fit
    c.frame_size = FRAMESIZE_SVGA;
    c.jpeg_quality = 12;
    c.fb_location = CAMERA_FB_IN_DRAM;
    Serial.println("No PSRAM found - falling back to 800x600");
  }

  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed: 0x%x\n", err);
    return false;
  }

  sensor_t *s = esp_camera_sensor_get();
  switch (s->id.PID) {
    case OV2640_PID: sensorName = "OV2640"; break;
    case OV3660_PID: sensorName = "OV3660"; break;
    case OV5640_PID: sensorName = "OV5640"; break;
    default:         sensorName = "other";  break;
  }
  s->set_vflip(s, CAM_VFLIP);
  s->set_hmirror(s, CAM_HMIRROR);
  s->set_whitebal(s, 1);      // auto white balance (grow lights have an odd spectrum)
  s->set_awb_gain(s, 1);
  s->set_exposure_ctrl(s, 1); // auto exposure
  s->set_gain_ctrl(s, 1);     // auto gain
  s->set_lenc(s, 1);          // lens shading correction (wide-angle lenses darken the corners)
  s->set_bpc(s, 1);           // black pixel correction
  s->set_wpc(s, 1);           // white pixel correction
  return true;
}

void loadTune() {
  sensor_t *s = esp_camera_sensor_get();
  prefs.begin("ggcam", true);
  tune.brightness  = prefs.getInt("tBri", 0);
  tune.contrast    = prefs.getInt("tCon", 0);
  tune.saturation  = prefs.getInt("tSat", 0);
  tune.ae_level    = prefs.getInt("tAe", 0);
  tune.aec2        = prefs.getInt("tAec2", s ? s->status.aec2 : 0);          // default: what the driver set
  tune.gainceiling = prefs.getInt("tGc", s ? s->status.gainceiling : 0);
  tune.sharpness   = prefs.getInt("tSha", -1);
  tune.quality     = prefs.getInt("tQ", CAM_JPEG_QUALITY);
  prefs.end();
}

void saveTune() {
  prefs.begin("ggcam", false);
  prefs.putInt("tBri", tune.brightness);
  prefs.putInt("tCon", tune.contrast);
  prefs.putInt("tSat", tune.saturation);
  prefs.putInt("tAe", tune.ae_level);
  prefs.putInt("tAec2", tune.aec2);
  prefs.putInt("tGc", tune.gainceiling);
  prefs.putInt("tSha", tune.sharpness);
  prefs.putInt("tQ", tune.quality);
  prefs.end();
}

void applyTune() {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) return;
  s->set_brightness(s, tune.brightness);
  s->set_contrast(s, tune.contrast);
  s->set_saturation(s, tune.saturation);
  s->set_ae_level(s, tune.ae_level);
  s->set_aec2(s, tune.aec2);
  s->set_gainceiling(s, (gainceiling_t)tune.gainceiling);
  jpegQ = tune.quality;
  s->set_quality(s, jpegQ);
  // The driver has no sharpness function for the OV2640; the sensor's edge enhancement is set
  // through its DSP registers 0x92/0x93 (same sequence as the hx-esp32-cam-fpv project).
  if (tune.sharpness >= 0 && s->id.PID == OV2640_PID) {
    static const uint8_t LEVEL[7] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F};
    s->set_reg(s, 0x92, 0xFF, 0x01);
    s->set_reg(s, 0x93, 0x20, tune.sharpness == 7 ? 0x20 : 0x00);   // bit 5: automatic / manual
    if (tune.sharpness < 7) {
      s->set_reg(s, 0x92, 0xFF, 0x01);
      s->set_reg(s, 0x93, 0x1F, LEVEL[tune.sharpness]);
    }
  }
  settleFrames = 8;
}

void setJpegQ(int q) {
  jpegQ = constrain(q, 0, 63);
  sensor_t *s = esp_camera_sensor_get();
  if (s) s->set_quality(s, jpegQ);
}

// Takes a fresh full-resolution picture into `shot`.
bool capture() {
  if (!camOk) return false;
  // With one frame buffer the driver hands out the frame that was grabbed right after the
  // previous capture, i.e. an old one -> drop two frames so the picture is current.
  int drop = 2 + settleFrames;
  settleFrames = 0;
  for (int i = 0; i < drop; i++) {
    feedWdt();                        // each grab can wait up to a few seconds
    camera_fb_t *old = esp_camera_fb_get();
    if (old) esp_camera_fb_return(old);
  }
  camera_fb_t *fb = nullptr;
  bool ok = false;
  for (int attempt = 0; attempt < 3 && !ok; attempt++) {
    feedWdt();
    fb = esp_camera_fb_get();
    ok = fb && fb->format == PIXFORMAT_JPEG && fb->len > 1024 && fb->buf[0] == 0xFF && fb->buf[1] == 0xD8;
    if (ok || attempt == 2) break;
    // No frame: a very detailed picture can be too big for the driver's buffer at this quality.
    // Compress one step more and try again.
    if (fb) { esp_camera_fb_return(fb); fb = nullptr; }
    if (jpegQ < 20) {
      setJpegQ(jpegQ + 1);
      qualitySteps++;
      Serial.printf("No frame - JPEG quality number raised to %d\n", jpegQ);
    }
  }
  if (ok) {
    // for the next picture: one step coarser when this one nearly filled the buffer, one step
    // back towards the best quality when there is room again (hysteresis 75..92 %)
    lastFbPct = fb->len * 100 / JPEG_FB_LIMIT;
    if (lastFbPct > 92 && jpegQ < 20) { setJpegQ(jpegQ + 1); qualitySteps++; }
    else if (lastFbPct < 75 && jpegQ > tune.quality) setJpegQ(jpegQ - 1);
  }
  if (ok && fb->len > shot.cap) {
    free(shot.buf);
    shot.cap = fb->len + 64 * 1024;
    shot.buf = (uint8_t *)(psramFound() ? ps_malloc(shot.cap) : malloc(shot.cap));
    if (!shot.buf) { shot.cap = 0; shot.len = 0; ok = false; }
  }
  if (ok) {
    memcpy(shot.buf, fb->buf, fb->len);
    shot.len = fb->len;
    shot.w = fb->width;
    shot.h = fb->height;
    shot.t = timeValid() ? time(nullptr) : 0;
    shot.ms = millis();
    if (captureFails) logEvent("Camera delivers pictures again");
    captureFails = 0;
  }
  if (fb) esp_camera_fb_return(fb);
  if (!ok) {
    captureFails++;
    Serial.printf("Capture failed (%u in a row)\n", captureFails);
    if (captureFails == 1) logEvent("Camera: no picture");
    if (captureFails == 3) {            // power the sensor down and start driver + sensor again
      logEvent("Camera restarted (driver + sensor)");
      esp_camera_deinit();
      pinMode(PWDN_GPIO_NUM, OUTPUT);
      digitalWrite(PWDN_GPIO_NUM, HIGH);
      delay(200);
      digitalWrite(PWDN_GPIO_NUM, LOW);
      delay(50);
      camOk = initCamera();
      if (camOk) { loadTune(); applyTune(); }
    }
    if (captureFails >= 5) ggRestart("camera not responding");   // only a full restart is left
  }
  return ok;
}

bool shotFresh() { return shot.len && millis() - shot.ms < CAM_SNAPSHOT_MAX_AGE_S * 1000UL; }

// ----------------------------------------------------------------------------
//  SD card (1-bit mode: leaves GPIO 4 alone, so the flash LED stays dark)
// ----------------------------------------------------------------------------
bool mountSd() {
  if (sdOk) return true;
  // A card that cannot be read (unformatted, exFAT, ...) is formatted to FAT, but only until a
  // card has worked once: after that a failed mount is far more likely a loose contact, and
  // formatting would wipe the photos. (A new card: format it as FAT32 on the PC.)
  prefs.begin("ggcam", true);
  bool used = prefs.getBool("sdUsed", false);
  prefs.end();
  // formatting a big card can take minutes -> watchdog off meanwhile
  bool wasOn = wdtOn;
  wdtPause();
  bool mounted = SD_MMC.begin("/sdcard", true, !used);
  if (wasOn) wdtResume();
  if (!mounted) {
    SD_MMC.end();
    if (used) logEvent("SD card not readable");
    return false;
  }
  if (SD_MMC.cardType() == CARD_NONE) {
    SD_MMC.end();
    return false;
  }
  if (!SD_MMC.exists(CAM_SD_DIR)) SD_MMC.mkdir(CAM_SD_DIR);
  sdOk = true;
  if (!used) {
    prefs.begin("ggcam", false);
    prefs.putBool("sdUsed", true);
    prefs.end();
  }
  Serial.printf("SD card mounted: %llu MB, %llu MB used\n",
                SD_MMC.totalBytes() / (1024 * 1024), SD_MMC.usedBytes() / (1024 * 1024));
  return true;
}

// Writes the current `shot` to the card. Returns the file name ("" = not saved).
String saveShotToSd() {
  if (!shot.len || !mountSd()) return "";
  String name;
  if (shot.t) {
    name = timeStr(shot.t, "%Y-%m-%d_%H-%M-%S") + ".jpg";
  } else {                                 // no clock yet -> running number
    prefs.begin("ggcam", false);
    uint32_t n = prefs.getUInt("seq", 0) + 1;
    prefs.putUInt("seq", n);
    prefs.end();
    name = "notime_" + String(n) + ".jpg";
  }
  String path = String(CAM_SD_DIR) + "/" + name;
  File f = SD_MMC.open(path, FILE_WRITE);
  size_t written = f ? f.write(shot.buf, shot.len) : 0;
  if (f) f.close();
  if (written != shot.len) {               // card pulled or full -> remount on the next try
    Serial.printf("SD write failed (%u of %u bytes)\n", (unsigned)written, (unsigned)shot.len);
    if (f) SD_MMC.remove(path);
    SD_MMC.end();
    sdOk = false;
    logEvent("SD write failed (card full or removed?)");
    return "";
  }
  sdSaved++;
  sdLastFile = name;
  Serial.printf("Saved %s (%u bytes)\n", path.c_str(), (unsigned)shot.len);
  return name;
}

// ----------------------------------------------------------------------------
//  Telegram worker. A task of its own does all internet traffic, so loop() (dashboard,
//  sensor, history, alerts) never waits for Telegram, not even during an internet outage.
//   - Outbox: messages and photos are sent in order. One that certainly did not arrive (no
//     connection, upload broke off, Telegram busy) stays first in line and is tried again until
//     it is through (at most TG_MAX_AGE_MS). One that was uploaded but not confirmed is not
//     repeated: it nearly always arrived, and a repeat would show up twice.
//   - Commands: long polling on one TLS connection that stays open; what arrives goes to
//     loop() through a queue (loop() owns all grow state).
// ----------------------------------------------------------------------------
constexpr uint32_t TG_MAX_AGE_MS = 12UL * 3600UL * 1000UL;
constexpr size_t TG_BOX_MAX = 40, TG_BOX_MAX_PHOTOS = 2;

struct TgJob {
  bool photo = false;
  String chat, text, parseMode;   // photo: text = caption
  uint8_t *jpg = nullptr;         // photo: own copy (PSRAM)
  size_t len = 0;
  uint32_t createdMs = 0;
  time_t createdT = 0;
  uint32_t testId = 0;            // != 0: the dashboard's test button waits for the result
  ~TgJob() { free(jpg); }
};
struct TgIn { String chat, text; };

QueueHandle_t tgOutQ = nullptr, tgInQ = nullptr;
TaskHandle_t tgTask = nullptr;
portMUX_TYPE tgMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t tgTaskBeat = 0;     // millis() of the task's last round (loop() watches it)
volatile uint32_t tgPending = 0;      // jobs in the outbox
volatile uint32_t tgSentCount = 0, tgDroppedCount = 0;
volatile bool tgReachable = true;
volatile uint32_t tgTestDone = 0;     // testId of the last finished test message
volatile int tgTestResult = 0;
char tgTestInfo[80] = "";

// photo result for the camera card and /status (written by the task, read by loop())
void tgSetLast(bool ok, const char *text) {
  time_t now = timeValid() ? time(nullptr) : 0;
  portENTER_CRITICAL(&tgMux);
  if (ok) tgLastOk = now;
  strlcpy(tgLastResult, text, sizeof(tgLastResult));
  portEXIT_CRITICAL(&tgMux);
}

String tgLastResultText() {
  char b[sizeof(tgLastResult)];
  portENTER_CRITICAL(&tgMux);
  memcpy(b, tgLastResult, sizeof(b));
  portEXIT_CRITICAL(&tgMux);
  return b;
}

// ---- network state (task only) ----
uint8_t tgFailures = 0;
uint32_t tgRetryAt = 0;
bool tgBackingOff() { return tgFailures && (int32_t)(millis() - tgRetryAt) < 0; }
void tgResult(bool ok) {
  if (ok) {
    if (!tgReachable) logEvent("Telegram reachable again");
    tgReachable = true;
    tgFailures = 0;
    return;
  }
  if (tgFailures < 10) tgFailures++;
  if (tgReachable && tgFailures >= 2) { tgReachable = false; logEvent("Telegram not reachable"); }
  tgRetryAt = millis() + min<uint32_t>(5000UL << min<uint8_t>(tgFailures, 5), 120000UL);   // 10 s .. 2 min
}

void tgSetupClient(WiFiClientSecure &c) {
  c.setInsecure();
  c.setTimeout(8);              // seconds (Core 2.x); the defaults (30 s connect, 120 s TLS
  c.setHandshakeTimeout(12);    // handshake) would hang on a dead internet link
}

// false = the connection broke off
bool tgWriteAll(WiFiClientSecure &c, const uint8_t *p, size_t n) {
  while (n) {
    esp_task_wdt_reset();
    size_t w = c.write(p, min(n, (size_t)2048));
    if (w == 0) return false;
    p += w;
    n -= w;
  }
  return true;
}
bool tgWriteAll(WiFiClientSecure &c, const String &s) { return tgWriteAll(c, (const uint8_t *)s.c_str(), s.length()); }

// Telegram's answer to an upload (the request says "Connection: close").
//  1 = confirmed, -1 = no usable answer (probably arrived: not repeated),
// -2 = refused (desc says why), 0 = Telegram busy or overloaded (429 / 5xx): try again later
int tgReadAnswer(WiFiClientSecure &c, String &desc) {
  String resp;
  uint8_t buf[256];
  for (uint32_t t0 = millis(); millis() - t0 < 20000;) {
    esp_task_wdt_reset();
    if (c.available() > 0) {
      int r = c.read(buf, sizeof(buf));
      if (r > 0 && resp.length() < 4096) resp.concat((const char *)buf, r);
      if (resp.indexOf("\"ok\":true") >= 0) break;
      continue;
    }
    if (!c.connected()) break;
    delay(10);
  }
  int code = resp.startsWith("HTTP/1.") ? resp.substring(9, 12).toInt() : 0;
  int d = resp.indexOf("\"description\":\"");
  if (d >= 0) desc = resp.substring(d + 15, resp.indexOf('"', d + 15));
  if (resp.indexOf("\"ok\":true") >= 0) return 1;
  if (code == 429 || code >= 500) { if (d < 0) desc = "Telegram busy (" + String(code) + ")"; return 0; }
  if (code >= 400) { if (d < 0) desc = "refused (" + String(code) + ")"; return -2; }
  desc = "uploaded, no confirmation";
  return -1;
}

int tgPostMessage(TgJob &j, String &desc) {
  WiFiClientSecure c;
  tgSetupClient(c);
  esp_task_wdt_reset();
  if (!c.connect("api.telegram.org", 443)) { desc = "no connection to Telegram"; return 0; }
  String text = j.text;
  if (j.createdT && millis() - j.createdMs > 120000)     // sent late: say when it happened
    text = "\xE2\x8F\xB1 " + timeStr(j.createdT, "%d.%m. %H:%M") + " \xC2\xB7 " + text;
  JsonDocument doc;
  doc["chat_id"] = j.chat;
  doc["text"] = text;
  if (j.parseMode.length()) doc["parse_mode"] = j.parseMode;
  doc["disable_web_page_preview"] = true;
  String body;
  serializeJson(doc, body);
  String head = String("POST /bot") + TELEGRAM_BOT_TOKEN + "/sendMessage HTTP/1.1\r\nHost: api.telegram.org\r\n"
                "Content-Type: application/json\r\nContent-Length: " + String(body.length()) +
                "\r\nConnection: close\r\n\r\n";
  if (!tgWriteAll(c, head) || !tgWriteAll(c, body)) { c.stop(); desc = "upload broke off"; return 0; }
  int r = tgReadAnswer(c, desc);
  c.stop();
  return r;
}

int tgPostPhoto(TgJob &j, String &desc) {
  WiFiClientSecure c;
  tgSetupClient(c);
  esp_task_wdt_reset();
  if (!c.connect("api.telegram.org", 443)) { desc = "no connection to Telegram"; return 0; }
  const bool asFile = CAM_TELEGRAM_AS_FILE;
  const char *boundary = "GreenGuardianCamBoundary";
  String head;
  head += String("--") + boundary + "\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + j.chat + "\r\n";
  head += String("--") + boundary + "\r\nContent-Disposition: form-data; name=\"caption\"\r\n\r\n" + j.text + "\r\n";
  head += String("--") + boundary + "\r\nContent-Disposition: form-data; name=\"" + (asFile ? "document" : "photo") +
          "\"; filename=\"tent.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n";
  String tail = String("\r\n--") + boundary + "--\r\n";
  String req = String("POST /bot") + TELEGRAM_BOT_TOKEN + (asFile ? "/sendDocument" : "/sendPhoto") + " HTTP/1.1\r\n"
               "Host: api.telegram.org\r\n"
               "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n"
               "Content-Length: " + String(head.length() + j.len + tail.length()) + "\r\n"
               "Connection: close\r\n\r\n";
  if (!tgWriteAll(c, req) || !tgWriteAll(c, head) || !tgWriteAll(c, j.jpg, j.len) || !tgWriteAll(c, tail)) {
    c.stop();
    desc = "upload broke off";
    return 0;
  }
  int r = tgReadAnswer(c, desc);
  c.stop();
  return r;
}

// a job is done (r = 1 confirmed, -1 unconfirmed, -2 refused / dropped)
void tgFinish(TgJob &j, int r, const String &desc) {
  if (r == 1 || r == -1) tgSentCount++;
  else { tgDroppedCount++; logEvent("Telegram: %.42s", desc.c_str()); }
  if (j.photo) tgSetLast(r == 1, r == 1 ? "sent" : desc.c_str());
  if (j.testId) {
    portENTER_CRITICAL(&tgMux);
    strlcpy(tgTestInfo, r == 1 ? "Message sent" : desc.c_str(), sizeof(tgTestInfo));
    tgTestResult = r;
    tgTestDone = j.testId;
    portEXIT_CRITICAL(&tgMux);
  }
}

// ---- commands: long polling on one TLS connection that stays open ----
// The request waits up to TG_LONGPOLL_S on Telegram's side; the task only looks for the answer
// between its other jobs, and a command is answered right away.
constexpr int TG_LONGPOLL_S = 25;
WiFiClientSecure tgPoll;
bool tgPollWaiting = false;          // request sent, answer not complete yet
uint32_t tgPollSentMs = 0, tgPollNextMs = 0;
String tgPollBuf;
long long tgOffset = 0;              // next update_id; asking for it confirms all before
volatile uint32_t tgPollConnects = 0, tgPollAnswers = 0, tgPollErrors = 0;
volatile time_t tgPollLastOk = 0;
volatile bool tgPollOpen = false;

void tgPollDrop(uint32_t retryMs) {
  tgPoll.stop();
  tgPollOpen = false;
  tgPollWaiting = false;
  tgPollBuf = "";
  tgPollNextMs = millis() + retryMs;
}

// Complete HTTP answer in tgPollBuf? Then its status and body. (Content-Length or chunked.)
bool tgPollBody(int &status, String &body, bool &close) {
  int he = tgPollBuf.indexOf("\r\n\r\n");
  if (he < 0) return false;
  String head = tgPollBuf.substring(0, he);
  head.toLowerCase();
  status = head.length() > 12 ? head.substring(9, 12).toInt() : 0;
  close = head.indexOf("connection: close") >= 0;
  size_t start = he + 4;
  int p = head.indexOf("content-length:");
  if (p >= 0) {
    size_t len = head.substring(p + 15).toInt();
    if (tgPollBuf.length() < start + len) return false;
    body = tgPollBuf.substring(start, start + len);
    return true;
  }
  if (head.indexOf("transfer-encoding: chunked") < 0) return false;   // unusual: the timeout handles it
  String out;
  size_t pos = start;
  for (;;) {
    int eol = tgPollBuf.indexOf("\r\n", pos);
    if (eol < 0) return false;
    size_t n = strtoul(tgPollBuf.substring(pos, eol).c_str(), nullptr, 16);
    if (n == 0) { body = out; return true; }
    if (tgPollBuf.length() < eol + 2 + n + 2) return false;
    out += tgPollBuf.substring(eol + 2, eol + 2 + n);
    pos = eol + 2 + n + 2;
  }
}

// getUpdates answer -> commands for loop(). false = not a valid answer.
bool tgHandleUpdates(const String &body) {
  JsonDocument doc;
  if (deserializeJson(doc, body) || !(doc["ok"] | false)) return false;
  for (JsonObject u : doc["result"].as<JsonArray>()) {
    long long id = u["update_id"] | 0LL;
    if (id >= tgOffset) tgOffset = id + 1;
    JsonObject m = u["message"];
    if (m.isNull()) continue;
    char chat[24] = "";
    serializeJson(m["chat"]["id"], chat, sizeof(chat));
    TgIn *in = new (std::nothrow) TgIn{chat, m["text"] | ""};
    if (in && xQueueSend(tgInQ, &in, 0) != pdTRUE) { delete in; logEvent("Telegram command dropped (queue full)"); }
  }
  return true;
}

void tgPollStep() {
  uint32_t now = millis();
  if (!tgPollWaiting) {
    if ((int32_t)(now - tgPollNextMs) < 0 || tgBackingOff()) return;
    if (!tgPoll.connected()) {
      esp_task_wdt_reset();
      tgPollConnects++;
      bool ok = tgPoll.connect("api.telegram.org", 443);
      esp_task_wdt_reset();
      tgResult(ok);
      if (!ok) { tgPollErrors++; tgPollDrop(5000); return; }
      tgPollOpen = true;
    }
    char req[256];
    int n = snprintf(req, sizeof(req),
                     "GET /bot%s/getUpdates?offset=%lld&limit=5&timeout=%d HTTP/1.1\r\n"
                     "Host: api.telegram.org\r\nConnection: keep-alive\r\n\r\n",
                     TELEGRAM_BOT_TOKEN, tgOffset, TG_LONGPOLL_S);
    if (n <= 0 || n >= (int)sizeof(req) || !tgWriteAll(tgPoll, (const uint8_t *)req, n)) {
      tgPollErrors++;
      tgPollDrop(2000);
      return;
    }
    tgPollWaiting = true;
    tgPollSentMs = now;
    tgPollBuf = "";
    return;
  }
  // waiting: take what has arrived (does not block)
  uint8_t buf[512];
  for (int i = 0; i < 16 && tgPoll.available() > 0; i++) {
    int r = tgPoll.read(buf, sizeof(buf));
    if (r <= 0) break;
    tgPollBuf.concat((const char *)buf, r);
  }
  int status = 0;
  bool close = false;
  String body;
  if (tgPollBody(status, body, close)) {
    tgPollWaiting = false;
    tgPollBuf = "";
    if (close) { tgPoll.stop(); tgPollOpen = false; }
    if (status == 200 && tgHandleUpdates(body)) {
      tgPollAnswers++;
      tgPollLastOk = timeValid() ? time(nullptr) : 0;
      tgResult(true);
      tgPollNextMs = millis();       // ask again right away (the next long poll)
    } else {
      tgPollErrors++;
      // 409 = another program polls this bot, 429 = too many requests: wait longer
      tgPollNextMs = millis() + (status == 409 || status == 429 ? 30000 : 5000);
    }
    return;
  }
  if (tgPollBuf.length() > 32768) { tgPollErrors++; tgPollDrop(5000); return; }
  if (now - tgPollSentMs > (TG_LONGPOLL_S + 15) * 1000UL) { tgPollErrors++; tgPollDrop(1000); return; }
  if (!tgPoll.connected()) tgPollDrop(1000);   // Telegram closed the connection: open a new one
}

// ---- the task ----
void tgTaskFn(void *) {
  esp_task_wdt_add(NULL);              // a hang in here restarts the camera as well
  std::deque<TgJob *> box;
  for (;;) {
    esp_task_wdt_reset();
    tgTaskBeat = millis();
    TgJob *nj;
    while (xQueueReceive(tgOutQ, &nj, 0) == pdTRUE) {
      box.push_back(nj);
      size_t photos = 0;
      for (TgJob *b : box) photos += b->photo;
      // full: the oldest photo goes first (pictures are big), else the oldest message
      while (box.size() > TG_BOX_MAX || photos > TG_BOX_MAX_PHOTOS) {
        auto it = box.begin();
        if (photos > TG_BOX_MAX_PHOTOS) while (!(*it)->photo) ++it;
        TgJob *old = *it;
        box.erase(it);
        photos -= old->photo;
        tgFinish(*old, -2, "outbox full, oldest dropped");
        delete old;
      }
    }
    tgPending = box.size();
    bool wifi = WiFi.status() == WL_CONNECTED;
    if (wifi && !box.empty() && !tgBackingOff()) {
      TgJob *j = box.front();
      String desc;
      int r;
      if (millis() - j->createdMs > TG_MAX_AGE_MS) {
        r = -2;
        desc = "not through for 12 h, dropped";
      } else {
        r = j->photo ? tgPostPhoto(*j, desc) : tgPostMessage(*j, desc);
        if (r == -2 && !j->photo && j->parseMode.length() && desc.indexOf("parse") >= 0) {
          j->parseMode = "";               // formatting refused: send it as plain text
          r = tgPostMessage(*j, desc);
        }
        tgResult(r == 1 || r == -2);      // an answer from Telegram = the internet works
      }
      if (r != 0) {                        // done; 0 = stays first in line, next try after the pause
        tgFinish(*j, r, desc);
        box.pop_front();
        delete j;
      }
      tgPending = box.size();
    }
    if (wifi) tgPollStep();
    else if (tgPollWaiting || tgPollOpen) tgPollDrop(5000);
    vTaskDelay(pdMS_TO_TICKS(box.empty() ? 50 : 10));
  }
}

// ---- used by loop() ----
bool tgQueue(TgJob *j) {
  if (!j) return false;
  if (!tgEnabled() || !tgOutQ) { delete j; return false; }
  j->createdMs = millis();
  j->createdT = timeValid() ? time(nullptr) : 0;
  if (xQueueSend(tgOutQ, &j, 0) != pdTRUE) {
    delete j;
    logEvent("Telegram queue full, message dropped");
    return false;
  }
  return true;
}

// Queues a message; true = it will be sent (also after an internet outage).
bool tgSendTo(const String &chat, const String &msg, const char *parseMode = "HTML") {
  TgJob *j = new (std::nothrow) TgJob;
  if (!j) return false;
  j->chat = chat;
  j->text = msg;
  j->parseMode = parseMode;
  return tgQueue(j);
}
bool tgSend(const String &msg) { return tgSendTo(TELEGRAM_CHAT_ID, msg); }

bool tgQueuePhoto(const uint8_t *jpg, size_t len, const String &caption) {
  TgJob *j = new (std::nothrow) TgJob;
  if (!j) return false;
  j->jpg = (uint8_t *)(psramFound() ? ps_malloc(len) : malloc(len));
  if (!j->jpg) { delete j; return false; }
  memcpy(j->jpg, jpg, len);
  j->len = len;
  j->photo = true;
  j->chat = TELEGRAM_CHAT_ID;
  j->text = caption;
  return tgQueue(j);
}

// Dashboard test button: queues a message and waits for the real result (max. 25 s).
int tgTest(const String &msg, String &info) {
  TgJob *j = new (std::nothrow) TgJob;
  if (!j) { info = "out of memory"; return 0; }
  uint32_t id = esp_random() | 1;
  j->chat = TELEGRAM_CHAT_ID;
  j->text = msg;
  j->parseMode = "HTML";
  j->testId = id;
  if (!tgQueue(j)) { info = "Telegram is not configured or the queue is full"; return 0; }
  for (uint32_t t0 = millis(); millis() - t0 < 25000;) {
    feedWdt();
    delay(50);
    if (tgTestDone == id) {
      char b[sizeof(tgTestInfo)];
      portENTER_CRITICAL(&tgMux);
      memcpy(b, tgTestInfo, sizeof(b));
      int r = tgTestResult;
      portEXIT_CRITICAL(&tgMux);
      info = b;
      return r;
    }
  }
  info = "Not through yet - it stays queued and is sent as soon as Telegram is reachable";
  return 0;
}

void startTelegram() {
  tgOutQ = xQueueCreate(16, sizeof(TgJob *));
  tgInQ = xQueueCreate(8, sizeof(TgIn *));
  tgSetupClient(tgPoll);
  // core 0 next to WiFi; loop() (dashboard) keeps core 1 for itself. 14 KB: TLS needs a deep stack.
  xTaskCreatePinnedToCore(tgTaskFn, "telegram", 14336, nullptr, 1, &tgTask, 0);
}

// Fresh picture -> SD card -> Telegram outbox. false = no picture.
bool photoJob(const char *title) {
  if (!capture()) { tgSetLast(false, "capture failed"); return false; }
  saveShotToSd();
  String caption = String("\xF0\x9F\x93\xB8 ") + title;           // camera emoji
  if (shot.t) caption += " \xC2\xB7 " + timeStr(shot.t, "%d.%m.%Y %H:%M");
  if (!tgQueuePhoto(shot.buf, shot.len, caption)) { tgSetLast(false, "not queued (memory or queue full)"); return false; }
  tgSetLast(false, "queued");
  return true;
}

void checkDailyPhoto() {
  if (CAM_PHOTO_HOUR < 0 || !timeValid()) return;
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  int key = (lt.tm_year + 1900) * 1000 + lt.tm_yday;
  if (lt.tm_hour != CAM_PHOTO_HOUR || key == lastPhotoKey) return;

  // at most 3 tries per day, 5 minutes apart (only a failed capture counts; sending is the
  // outbox's job and is retried there)
  if (photoTryKey != key) { photoTryKey = key; photoTries = 0; }
  if (photoTries >= 3 || (photoTries > 0 && millis() - photoTryMs < 5UL * 60UL * 1000UL)) return;
  photoTries++;
  photoTryMs = millis();

  if (photoJob("Daily tent photo")) {
    lastPhotoKey = key;
    prefs.begin("ggcam", false);
    prefs.putInt("photoKey", lastPhotoKey);
    prefs.end();
  } else if (photoTries >= 3) {
    logEvent("Daily photo failed 3 times");
  }
}

// ----------------------------------------------------------------------------
//  ESP-NOW link to the sensor ESP32 (see gg_now.h)
//  The sensor sends its readings every 2 s; a small task answers each packet at once
//  with the clock and a pending command, so the sensor also hears us while loop() is
//  busy with a Telegram upload.
// ----------------------------------------------------------------------------
portMUX_TYPE linkMux = portMUX_INITIALIZER_UNLOCKED;
GgState rxState;                 // latest packet (written by the WiFi task)
uint8_t rxMac[6];
volatile uint32_t rxCount = 0;
TaskHandle_t linkTask = nullptr;

struct PendingCmd { uint32_t id; uint8_t cmd; int16_t arg; uint32_t ms; } pend = {};

GgState sen = {};                // copy used by loop()
uint32_t senCount = 0;           // rxCount of that copy
uint32_t senSeenMs = 0;          // millis() of the last packet, 0 = never since boot
uint8_t senMac[6];
bool senPeer = false;

bool sensorOnline() { return senSeenMs && millis() - senSeenMs < GG_SENSOR_OFFLINE_MS; }
bool sensorReady() { return sensorOnline() && !(sen.flags & GG_F_WARMING_UP); }

void onNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (!ggValid(data, len, GG_STATE, sizeof(GgState))) return;
  portENTER_CRITICAL(&linkMux);
  memcpy(&rxState, data, sizeof(rxState));
  memcpy(rxMac, mac, 6);
  rxCount++;
  portEXIT_CRITICAL(&linkMux);
  if (linkTask) xTaskNotifyGive(linkTask);
}

// answers every state packet (and sends a new command right away)
void linkTaskFn(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint8_t mac[6];
    GgCtrl c = {};
    ggHeader(c.h, GG_CTRL);
    portENTER_CRITICAL(&linkMux);
    memcpy(mac, rxMac, 6);
    if (pend.id && millis() - pend.ms < 10000) { c.cmdId = pend.id; c.cmd = pend.cmd; c.arg = pend.arg; }
    portEXIT_CRITICAL(&linkMux);
    if (!rxCount) continue;
    c.epoch = timeValid() ? (uint32_t)time(nullptr) : 0;
    c.camWifi = WiFi.status() == WL_CONNECTED;
    if (!esp_now_is_peer_exist(mac)) {
      esp_now_peer_info_t p = {};
      memcpy(p.peer_addr, mac, 6);
      p.channel = 0;             // = the channel of our WiFi connection
      p.ifidx = WIFI_IF_STA;
      esp_now_add_peer(&p);
    }
    esp_now_send(mac, (const uint8_t *)&c, sizeof(c));
  }
}

void setupNow() {
  if (esp_now_init() != ESP_OK) { Serial.println("ESP-NOW init failed"); return; }
  esp_now_register_recv_cb(onNowRecv);
  xTaskCreatePinnedToCore(linkTaskFn, "gglink", 4096, nullptr, 2, &linkTask, 0);
}

// Sends a command to the sensor and waits for its answer. false = no answer.
bool sensorCommand(uint8_t cmd, int16_t arg, uint8_t &result, int16_t &value, uint32_t timeoutMs = 5000);

// ----------------------------------------------------------------------------
//  Grow state (comes from the sensor; same names as in the old all-in-one firmware)
// ----------------------------------------------------------------------------
struct MinMax { float lo = NAN, hi = NAN; };
MinMax mmTemp, mmHum, mmSoil;
time_t mmSince = 0;
float avgTemp = NAN, avgHum = NAN, avgRaw = NAN;
int soilPct = -1;
int dryRaw = 0, wetRaw = 0;
int alertThreshold = DEFAULT_ALERT_THRESHOLD;

// owned by the camera
int reportHour = DEFAULT_REPORT_HOUR;   // -1 = daily report off
time_t lastWatered = 0;
int lastReportKey = 0;                  // year*1000 + yday of last daily report

bool growPrefsSaved = false;            // false = never saved: take over the sensor's old values

void loadGrowSettings() {
  prefs.begin("ggcam", true);
  growPrefsSaved = prefs.isKey("repHour");
  reportHour = prefs.getInt("repHour", DEFAULT_REPORT_HOUR);
  lastWatered = prefs.getULong("watered", 0);
  lastReportKey = prefs.getInt("repKey", 0);
  prefs.end();
}

void saveSettings() {
  prefs.begin("ggcam", false);
  prefs.putInt("repHour", reportHour);
  prefs.putULong("watered", lastWatered);
  prefs.putInt("repKey", lastReportKey);
  prefs.end();
  growPrefsSaved = true;
}

inline float from10(int16_t v) { return v == GG_NO_VAL ? NAN : v / 10.0f; }
inline float fromInt(int16_t v) { return v == GG_NO_VAL ? NAN : (float)v; }

bool sensorRebooted = false;     // set when the sensor's uptime jumped back
uint32_t sensorRebootReason = 0;
bool sensorRebootDar = false;
char sensorRebootCause[25];
uint32_t senLost = 0;          // state packets that never arrived (gaps in seq)
const char *resetText(uint32_t r);

// Takes over the newest sensor packet (if any) and refreshes the grow values.
void handleSensor() {
  if (rxCount != senCount) {
    GgState s;
    uint32_t n;
    portENTER_CRITICAL(&linkMux);
    s = rxState;
    n = rxCount;
    memcpy(senMac, rxMac, 6);
    portEXIT_CRITICAL(&linkMux);
    if (senSeenMs && s.uptime + 10 < sen.uptime) {   // uptime went back: the sensor restarted
      sensorRebooted = true;
      sensorRebootReason = s.resetReason;
      sensorRebootDar = s.flags & GG_F_DAR_BOOT;
      memcpy(sensorRebootCause, s.restartCause, sizeof(s.restartCause));
      sensorRebootCause[24] = 0;
      logEvent("Sensor restarted: %s", ggResetText(resetText(s.resetReason), sensorRebootCause).c_str());
    } else if (senSeenMs) {                          // same run: what changed?
      if (s.seq > sen.seq + 1 && s.seq - sen.seq < 100000) senLost += s.seq - sen.seq - 1;
      if ((s.flags ^ sen.flags) & GG_F_DHT_OK) logEvent(s.flags & GG_F_DHT_OK ? "DHT22 delivers values again" : "DHT22 not responding");
      if ((s.flags ^ sen.flags) & GG_F_WIFI) logEvent(s.flags & GG_F_WIFI ? "Sensor joined the WiFi (updates possible)" : "Sensor left the WiFi");
      if (s.rescans > sen.rescans) logEvent("Sensor searched the WiFi channel (%u)", s.rescans);
      if (s.fallbacks > sen.fallbacks) logEvent("Sensor joined WiFi by itself (camera silent)");
      if ((sen.flags & GG_F_OTA_PENDING) && !(s.flags & GG_F_OTA_PENDING)) logEvent("Sensor firmware confirmed");
      if ((s.sensorFlags ^ sen.sensorFlags) & GG_S_SHT45)
        logEvent(s.sensorFlags & GG_S_SHT45 ? "SHT45 found: replaces the DHT22" : "SHT45 not answering: DHT22 takes over");
      if ((s.sensorFlags ^ sen.sensorFlags) & GG_S_STEMMA)
        logEvent(s.sensorFlags & GG_S_STEMMA ? "STEMMA soil sensor found, takes over" : "STEMMA soil sensor gone: analog takes over");
      if (s.i2cRecoveries > sen.i2cRecoveries) logEvent("I2C bus freed (a sensor hung)");
    } else if (s.sensorFlags) {                      // first packet since the camera started
      logEvent("Sensors: %s, %s soil", s.sensorFlags & GG_S_SHT45 ? "SHT45" : "DHT22", s.sensorFlags & GG_S_STEMMA ? "STEMMA" : "analog");
    }
    if (senSeenMs && s.build != sen.build) logEvent("Sensor firmware %08X", (unsigned)s.build);
    // settings of the old all-in-one sensor firmware: taken over once
    if (!growPrefsSaved) {
      if (s.legacyReportHour != -2) {
        reportHour = s.legacyReportHour;
        if (!lastWatered) lastWatered = s.legacyWatered;
        lastReportKey = s.legacyReportKey;
        Serial.println("Took over report hour / last watering from the sensor");
      }
      saveSettings();
    }
    sen = s;
    senCount = n;
    senSeenMs = millis() ? millis() : 1;
  }
  bool on = sensorOnline();
  avgTemp = on ? from10(sen.temp10) : NAN;
  avgHum = on ? from10(sen.hum10) : NAN;
  soilPct = on ? sen.soilPct : -1;
  avgRaw = on && sen.soilMv ? (float)sen.soilMv : NAN;
  if (senSeenMs) {                  // settings and min/max stay valid while the sensor is away
    dryRaw = sen.dryMv;
    wetRaw = sen.wetMv;
    alertThreshold = sen.threshold;
    mmTemp.lo = from10(sen.tLo10); mmTemp.hi = from10(sen.tHi10);
    mmHum.lo = from10(sen.hLo10);  mmHum.hi = from10(sen.hHi10);
    mmSoil.lo = fromInt(sen.sLo);  mmSoil.hi = fromInt(sen.sHi);
    mmSince = sen.mmSince;
  }
}

bool sensorCommand(uint8_t cmd, int16_t arg, uint8_t &result, int16_t &value, uint32_t timeoutMs) {
  if (!sensorOnline()) return false;
  // random id: a counter would start again at 1 after a camera restart, and the sensor
  // (which remembers the last id it ran) would skip that command and repeat an old answer
  uint32_t id = esp_random() | 1;
  portENTER_CRITICAL(&linkMux);
  pend = {id, cmd, arg, millis()};
  portEXIT_CRITICAL(&linkMux);
  if (linkTask) xTaskNotifyGive(linkTask);   // send it now, not only with the next answer
  uint32_t t0 = millis();
  bool ok = false;
  while (millis() - t0 < timeoutMs) {
    feedWdt();
    delay(20);
    handleSensor();
    if (sen.ackId == id) { result = sen.ackResult; value = sen.ackValue; ok = true; break; }
  }
  portENTER_CRITICAL(&linkMux);
  pend.id = 0;
  portEXIT_CRITICAL(&linkMux);
  return ok;
}

const char *resetText(uint32_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_SW:        return "software restart";
    case ESP_RST_PANIC:     return "crash (panic)";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "watchdog";
    case ESP_RST_BROWNOUT:  return "brownout (power supply!)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_EXT:       return "reset pin";
    default:                return "unknown";
  }
}

// Adafruit DHT library formula (Rothfusz regression), Celsius in and out
float calcHeatIndex(float t, float rh) {
  if (isnan(t) || isnan(rh)) return NAN;
  float f = t * 1.8f + 32;
  float hi = 0.5f * (f + 61.0f + ((f - 68.0f) * 1.2f) + (rh * 0.094f));
  if (hi > 79) {
    hi = -42.379f + 2.04901523f * f + 10.14333127f * rh - 0.22475541f * f * rh - 0.00683783f * f * f -
         0.05481717f * rh * rh + 0.00122874f * f * f * rh + 0.00085282f * f * rh * rh - 0.00000199f * f * f * rh * rh;
    if (rh < 13 && f >= 80 && f <= 112) hi -= ((13 - rh) * 0.25f) * sqrtf((17 - fabsf(f - 95)) * 0.05882f);
    else if (rh > 85 && f >= 80 && f <= 87) hi += ((rh - 85) * 0.1f) * ((87 - f) * 0.2f);
  }
  return (hi - 32) / 1.8f;
}

// ----------------------------------------------------------------------------
//  Grow logic (moved here from the sensor ESP32)
// ----------------------------------------------------------------------------
String fmt(float v, int dec, const char *unit = "") {
  if (isnan(v)) return "--";
  return String(v, dec) + unit;
}

String timeAgo(time_t t) {
  if (t == 0 || !timeValid()) return "never";
  long s = time(nullptr) - t;
  if (s < 0) s = 0;
  if (s < 3600) return String(s / 60) + " min ago";
  if (s < 86400) return String(s / 3600) + " h ago";
  return String(s / 86400) + " d " + String((s % 86400) / 3600) + " h ago";
}

float svp(float t) { return 0.6108f * expf(17.27f * t / (t + 237.3f)); }

// Leaf VPD in kPa
float calcVpd(float t, float rh) {
  if (isnan(t) || isnan(rh)) return NAN;
  float v = svp(t - LEAF_TEMP_OFFSET) - svp(t) * rh / 100.0f;
  return v < 0 ? 0 : v;
}

float calcDewPoint(float t, float rh) {
  if (isnan(t) || isnan(rh) || rh <= 0) return NAN;
  const float a = 17.27f, b = 237.7f;
  float g = a * t / (b + t) + logf(rh / 100.0f);
  return b * g / (a - g);
}

const char *vpdStage(float v) {
  if (isnan(v)) return "--";
  if (v < 0.4f) return "too low - mold risk";
  if (v < 0.8f) return "seedlings / clones";
  if (v < 1.2f) return "vegetative sweet spot";
  if (v < 1.6f) return "flowering sweet spot";
  return "too high - plants stressed";
}

constexpr int HIST_HOURS = 48;
constexpr int HIST_N = HIST_HOURS * 12;      // one point every 5 minutes
constexpr uint32_t HIST_INTERVAL_MS = 5UL * 60UL * 1000UL;
constexpr int16_t NO_VAL = INT16_MIN;

struct HistPoint { uint32_t t; int16_t soil; int16_t temp10; int16_t hum10; };
HistPoint hist[HIST_N];
int histHead = 0, histCount = 0;

bool dryAlertActive = false;
uint32_t dryAlertLastMs = 0;
constexpr uint32_t DRY_REMINDER_MS = 6UL * 3600UL * 1000UL;  // remind every 6 h
bool hotAlertActive = false, coldAlertActive = false;

// Watering detection: soil % every 30 s over the last 15 minutes; a rise of WATER_RISE points
// that ends above WATER_MIN_PCT counts as watering. Across a gap (camera restart, sensor away)
// the first value is compared with the last one in the history, so a watering during the gap
// is not missed either.
// Moving the sensor makes the reading dip and come back (twice on 9 Dec: 86 -> 98 and 68 -> 81),
// so a rise only counts if it ends above 90 % and the soil was not already above 90 % in the
// hour before (soil does not dry out by 12 points within an hour, a dip like that is the sensor).
constexpr int WATER_WIN = 30, WATER_RISE = 12, WATER_MIN_PCT = 90;
int waterWindow[WATER_WIN];
int waterWindowIdx = 0, waterWindowCount = 0;
bool waterGapChecked = false;

String statusReport(const char *title) {
  float vpd = calcVpd(avgTemp, avgHum);
  String s = "🌿 <b>" + String(title) + "</b>\n\n";
  if (!sensorOnline()) s += "⚠️ <b>Sensor ESP not reachable</b> – values missing\n\n";
  s += "💧 Soil moisture: <b>" + (soilPct < 0 ? String("--") : String(soilPct) + " %") + "</b>\n";
  s += "🌡️ Temperature: <b>" + fmt(avgTemp, 1, " °C") + "</b>\n";
  s += "💨 Air humidity: <b>" + fmt(avgHum, 1, " %") + "</b>\n";
  s += "🍃 VPD: <b>" + fmt(vpd, 2, " kPa") + "</b> (" + vpdStage(vpd) + ")\n";
  s += "❄️ Dew point: " + fmt(calcDewPoint(avgTemp, avgHum), 1, " °C") + "\n\n";
  s += "📈 <b>Min / Max</b>\n";
  s += "  Soil: " + fmt(mmSoil.lo, 0, "%") + " / " + fmt(mmSoil.hi, 0, "%") + "\n";
  s += "  Temp: " + fmt(mmTemp.lo, 1, "°C") + " / " + fmt(mmTemp.hi, 1, "°C") + "\n";
  s += "  Hum:  " + fmt(mmHum.lo, 1, "%") + " / " + fmt(mmHum.hi, 1, "%") + "\n\n";
  s += "🚿 Last watered: " + timeAgo(lastWatered) + "\n";
  if (soilPct >= 0 && soilPct < alertThreshold) s += "\n⚠️ <b>Your girls are thirsty – time to water!</b>";
  else s += "\n✅ Plants are happy. Stay green! 🌱";
  return s;
}

void markWatered(bool notify) {
  if (timeValid()) lastWatered = time(nullptr);
  dryAlertActive = false;
  saveSettings();
  if (notify) tgSend("🚿 Watering detected – soil now at <b>" + String(soilPct) + " %</b>. Thanks for taking care of the girls! 💚");
}

// ----------------------------------------------------------------------------
//  Telegram commands (from the worker's queue); handled here because loop() owns the grow state
// ----------------------------------------------------------------------------
void tgCommand(const String &chat, String cmd) {
  if (chat != TELEGRAM_CHAT_ID) {
    tgSendTo(chat, "🚫 This is a private grow. Your chat ID is: " + chat, "");
    return;
  }
  cmd.trim();
  if (cmd.startsWith("/status")) {
    tgSend(statusReport("Grow Status"));
  } else if (cmd.startsWith("/watered")) {
    markWatered(false);
    tgSend("🚿 Watering logged. 💚");
  } else if (cmd.startsWith("/photo")) {
    tgRequested = true;              // the camera sends the picture itself, no extra message
  } else if (cmd.startsWith("/log")) {
    tgSend("📋 <b>Last events</b>\n\n" + eventsText(15));
  } else {
    tgSend(String("🌿 <b>Green Guardian</b>\n\n"
                  "/status – current values\n"
                  "/watered – log a watering\n"
                  "/photo – picture from the tent camera\n"
                  "/log – last events (restarts, outages)\n"
                  "/help – this message\n\n"
                  "Dashboard: http://") + WiFi.localIP().toString() + "  or  http://" HOSTNAME ".local");
  }
}

void tgProcessInbox() {
  TgIn *in;
  while (tgInQ && xQueueReceive(tgInQ, &in, 0) == pdTRUE) {
    tgCommand(in->chat, in->text);
    delete in;
  }
}

void recordHistory() {
  HistPoint &p = hist[histHead];
  p.t = timeValid() ? (uint32_t)time(nullptr) : 0;
  p.soil = soilPct >= 0 ? soilPct : NO_VAL;
  p.temp10 = isnan(avgTemp) ? NO_VAL : (int16_t)lroundf(avgTemp * 10);
  p.hum10 = isnan(avgHum) ? NO_VAL : (int16_t)lroundf(avgHum * 10);
  histHead = (histHead + 1) % HIST_N;
  if (histCount < HIST_N) histCount++;
}

// 48 h history survives restarts / power cuts: saved to the flash file system after every point
// (and before planned restarts), written to a temp file first so a power cut can't corrupt it.
constexpr uint32_t HIST_MAGIC = 0x47474831;   // "GGH1"
bool fsOk = false;

void saveHistory() {
  if (!fsOk) return;
  File f = LittleFS.open("/hist.tmp", "w");
  if (!f) return;
  uint32_t hdr[3] = {HIST_MAGIC, (uint32_t)histHead, (uint32_t)histCount};
  bool ok = f.write((const uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr) &&
            f.write((const uint8_t *)hist, sizeof(hist)) == sizeof(hist);
  f.close();
  if (ok) LittleFS.rename("/hist.tmp", "/hist.bin");   // replaces the old file atomically
}

void loadHistory() {
  histHead = histCount = 0;
  if (!fsOk) return;
  const char *path = LittleFS.exists("/hist.bin") ? "/hist.bin" : "/hist.tmp";
  File f = LittleFS.open(path, "r");
  if (!f) return;
  uint32_t hdr[3];
  size_t n = f.size() >= sizeof(hdr) ? (f.size() - sizeof(hdr)) / sizeof(HistPoint) : 0;   // ring size in the file
  bool ok = (n == HIST_N || n == 288) && f.size() == sizeof(hdr) + n * sizeof(HistPoint) &&   // 288 = older 24 h file
            f.read((uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr) && hdr[0] == HIST_MAGIC && hdr[1] < n && hdr[2] <= n;
  if (ok && n == HIST_N) {
    ok = f.read((uint8_t *)hist, sizeof(hist)) == sizeof(hist);
    if (ok) { histHead = hdr[1]; histCount = hdr[2]; }
  } else if (ok) {                     // smaller ring: copy the points in order
    HistPoint *old = (HistPoint *)malloc(n * sizeof(HistPoint));
    ok = old && f.read((uint8_t *)old, n * sizeof(HistPoint)) == n * sizeof(HistPoint);
    if (ok) {
      int start = (hdr[1] - hdr[2] + n) % n;
      for (uint32_t i = 0; i < hdr[2]; i++) hist[i] = old[(start + i) % n];
      histCount = hdr[2];
      histHead = histCount % HIST_N;
    }
    free(old);
  }
  f.close();
  if (!ok) histHead = histCount = 0;
  Serial.printf("History restored: %d points\n", histCount);
}

// true if a history point 15..75 min old shows more than WATER_MIN_PCT (= the soil was wet already)
bool wasWetRecently() {
  if (!timeValid()) return false;
  uint32_t now = time(nullptr);
  for (int i = 1; i <= histCount; i++) {
    const HistPoint &p = hist[(histHead - i + HIST_N) % HIST_N];
    if (!p.t || now - p.t > 75UL * 60UL) break;
    if (p.soil != NO_VAL && now - p.t >= 15UL * 60UL && p.soil > WATER_MIN_PCT) return true;
  }
  return false;
}

void checkWatering() {
  if (soilPct < 0 || !sensorReady()) {        // gap: start over, compare with the history later
    waterWindowCount = 0;
    waterGapChecked = false;
    return;
  }
  bool recentlyLogged = timeValid() && lastWatered && time(nullptr) - lastWatered < 3600;
  if (!waterGapChecked && timeValid()) {      // first value after a gap
    waterGapChecked = true;
    uint32_t now = time(nullptr);
    for (int i = 1; i <= histCount; i++) {    // newest value from before the gap (max. 6 h old)
      const HistPoint &p = hist[(histHead - i + HIST_N) % HIST_N];
      if (!p.t || now - p.t > 6UL * 3600UL) break;
      if (p.soil == NO_VAL || now - p.t < 180) continue;
      if (soilPct > WATER_MIN_PCT && soilPct - p.soil >= WATER_RISE && !recentlyLogged) {
        logEvent("Watering detected after a gap (%d -> %d %%)", p.soil, soilPct);
        markWatered(true);
        return;
      }
      break;
    }
  }
  waterWindow[waterWindowIdx] = soilPct;
  waterWindowIdx = (waterWindowIdx + 1) % WATER_WIN;
  if (waterWindowCount < WATER_WIN) waterWindowCount++;
  int lowest = 101;
  for (int i = 0; i < waterWindowCount; i++) lowest = min(lowest, waterWindow[(waterWindowIdx - 1 - i + WATER_WIN) % WATER_WIN]);
  if (soilPct > WATER_MIN_PCT && soilPct - lowest >= WATER_RISE && !recentlyLogged && !wasWetRecently()) {
    logEvent("Watering detected (%d -> %d %%)", lowest, soilPct);
    markWatered(true);
    waterWindowCount = 0;
  }
}

void checkAlerts() {
  if (!sensorReady()) return;

  // --- soil moisture ---
  if (soilPct >= 0) {
    if (soilPct < alertThreshold) {
      if (!dryAlertActive || millis() - dryAlertLastMs > DRY_REMINDER_MS) {
        bool reminder = dryAlertActive;
        if (tgSend(String(reminder ? "⏰ Reminder: " : "") +
                   "🥵 <b>Water me!</b>\nSoil moisture dropped to <b>" + String(soilPct) +
                   " %</b> (threshold " + String(alertThreshold) + " %).\nYour girls are thirsty 🌿💧")) {
          dryAlertActive = true;
          dryAlertLastMs = millis();
        }
      }
    } else if (soilPct >= alertThreshold + 5) {
      dryAlertActive = false;
    }
  }

  // --- temperature ---
  if (!isnan(avgTemp)) {
    if (!hotAlertActive && avgTemp > TEMP_HIGH_ALERT) {
      if (tgSend("🔥 <b>Too hot!</b> Temperature is " + fmt(avgTemp, 1, " °C") + ". Check ventilation.")) hotAlertActive = true;
    } else if (hotAlertActive && avgTemp < TEMP_HIGH_ALERT - 1) hotAlertActive = false;

    if (!coldAlertActive && avgTemp < TEMP_LOW_ALERT) {
      if (tgSend("🥶 <b>Too cold!</b> Temperature is " + fmt(avgTemp, 1, " °C") + ".")) coldAlertActive = true;
    } else if (coldAlertActive && avgTemp > TEMP_LOW_ALERT + 1) coldAlertActive = false;
  }
}

void checkDailyReport() {
  if (reportHour < 0 || !timeValid()) return;
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  int key = (lt.tm_year + 1900) * 1000 + lt.tm_yday;
  if (lt.tm_hour == reportHour && key != lastReportKey) {
    if (tgSend(statusReport("Daily Grow Report"))) {
      lastReportKey = key;
      saveSettings();
    }
  }
}

void putNum(JsonObject o, const char *k, float v, int dec) {
  if (isnan(v)) o[k] = nullptr;
  else o[k] = serialized(String(v, dec));
}

// Writes to the current web client, but never for longer than timeoutMs in total.
// WiFiClient::write() waits up to 10 s per call as soon as the browser stops acknowledging
// (phone sleeps / drops off the weak WiFi mid-transfer). The old chunked /history did ~25
// such writes and kept loop() stuck for over 90 s -> task watchdog reset (seen in a core dump).
bool sendBounded(const char *buf, size_t len, uint32_t timeoutMs) {
  int fd = server.client().fd();
  uint32_t t0 = millis();
  while (len) {
    if (fd < 0 || millis() - t0 >= timeoutMs) return false;
    int n = lwip_send(fd, buf, len, MSG_DONTWAIT);
    if (n > 0) { buf += n; len -= n; continue; }
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return false;   // connection gone
    delay(5);   // send buffer full: wait for the browser to acknowledge
  }
  return true;
}

// GET /history?hours=N (1..48). Without it the last 24 h, as older clients (desktop widget) expect.
void handleHistory() {
  int hours = server.hasArg("hours") ? constrain((int)server.arg("hours").toInt(), 1, HIST_HOURS) : 24;
  int count = min(histCount, hours * 12 + 1);
  uint32_t from = timeValid() ? (uint32_t)time(nullptr) - hours * 3600UL : 0;
  // built in RAM (up to ~16 KB, PSRAM) and sent in one go with a time limit, see sendBounded()
  String out;
  out.reserve(count * 28 + 8);
  out = "[";
  int start = (histHead - count + HIST_N) % HIST_N;
  // points recorded before NTP sync have t = 0; once the history has real timestamps they
  // would break the chart's time axis, so leave them out
  bool newestTimed = histCount && hist[(histHead - 1 + HIST_N) % HIST_N].t > 0;
  bool first = true;
  for (int i = 0; i < count; i++) {
    const HistPoint &p = hist[(start + i) % HIST_N];
    if (newestTimed && p.t == 0) continue;
    if (from && p.t && p.t < from) continue;
    out += first ? "[" : ",[";
    first = false;
    out += String(p.t) + ",";
    out += (p.soil == NO_VAL ? String("null") : String(p.soil)) + ",";
    out += (p.temp10 == NO_VAL ? String("null") : String(p.temp10 / 10.0f, 1)) + ",";
    out += (p.hum10 == NO_VAL ? String("null") : String(p.hum10 / 10.0f, 1)) + "]";
  }
  out += "]";
  server.setContentLength(out.length());
  server.send(200, "application/json", "");   // header only (fits the empty send buffer at once)
  sendBounded(out.c_str(), out.length(), 8000);
}

// Raw core dump the ESP-IDF wrote to the flash partition on the last crash / watchdog reset
// (ELF format, read with esp-coredump / gdb against the matching firmware.elf).
void handleCoreDump() {
  size_t addr = 0, size = 0;
  if (esp_core_dump_image_get(&addr, &size) != ESP_OK || size == 0) {
    server.send(404, "text/plain", "no core dump");
    return;
  }
  server.setContentLength(size);
  server.send(200, "application/octet-stream", "");
  static uint8_t buf[1024];
  for (size_t off = 0; off < size; off += sizeof(buf)) {
    size_t n = min(sizeof(buf), size - off);
    if (spi_flash_read(addr + off, buf, n) != ESP_OK) return;
    feedWdt();
    if (!sendBounded((const char *)buf, n, 5000)) return;
  }
}

void sendResult(bool ok, const String &msg) {
  JsonDocument doc;
  doc["ok"] = ok;
  doc["msg"] = msg;
  String out;
  serializeJson(doc, out);
  server.send(ok ? 200 : 400, "application/json", out);
}

// POST /api/watered            -> watered now
// POST /api/watered?at=<unix>   -> watered at that time (e.g. a watering the camera missed)
void handleWatered() {
  long at = server.hasArg("at") ? server.arg("at").toInt() : 0;
  if (at > 1700000000 && timeValid() && at <= (long)time(nullptr)) {
    lastWatered = at;
    dryAlertActive = false;
    saveSettings();
  } else {
    markWatered(false);
  }
  sendResult(true, "Watering logged");
}

void handleTelegramTest() {
  if (!tgEnabled()) return sendResult(false, "Telegram is not configured (see config.h)");
  String info;
  int r = tgTest(statusReport("Test from the dashboard"), info);
  sendResult(r == 1, info);
}

// ----------------------------------------------------------------------------
//  Sensor link watch: Telegram on sensor restarts and long outages
// ----------------------------------------------------------------------------
bool bootMsgSent = false;
bool senOfflineAlert = false;
bool senRebootMsgPending = false;

void checkSensorLink() {
  static bool wasOnline = false;
  bool on = sensorOnline();
  if (on != wasOnline) {
    wasOnline = on;
    if (on) logEvent("Sensor link up (channel %u)", sen.channel);
    else logEvent("Sensor link lost");
  }
  if (sensorRebooted) { sensorRebooted = false; senRebootMsgPending = true; }
  if (senRebootMsgPending && tgSend(String("🔄 <b>Sensor ESP restarted</b>\nReason: ") + ggResetText(resetText(sensorRebootReason), sensorRebootCause) +
                                    (sensorRebootDar ? " (DHT22 not responding for 5 min)" : ""))) {
    senRebootMsgPending = false;
  }
  bool longGone = senSeenMs ? millis() - senSeenMs > 5UL * 60UL * 1000UL : millis() > 5UL * 60UL * 1000UL;
  if (!senOfflineAlert && longGone) {
    if (tgSend("📡 <b>Sensor ESP not reachable</b> for 5 minutes (ESP-NOW). No values, no alerts until it is back.\n"
               "It joins the WiFi by itself now, so an update is possible.")) senOfflineAlert = true;
  } else if (senOfflineAlert && sensorOnline()) {
    if (tgSend("📡 Sensor ESP is back. 💚")) senOfflineAlert = false;
  }
  if (!bootMsgSent && WiFi.status() == WL_CONNECTED && tgEnabled()) {
    bootMsgSent = tgSend("🌱 <b>Green Guardian is online</b>\nDashboard: http://" + WiFi.localIP().toString() +
                         "  or  http://" HOSTNAME ".local\nReset reason: " + ggResetText(resetReasonText(), ggLastCause) +
                         "\nSend /help for commands.");
  }
}

// ----------------------------------------------------------------------------
//  Dashboard API (same URLs and JSON keys as the old sensor firmware)
// ----------------------------------------------------------------------------
void handleData() {
  JsonDocument doc;
  JsonObject d = doc.to<JsonObject>();
  // keys "moisture", "temp", "humidity" are used by the Android widget
  if (soilPct >= 0) d["moisture"] = soilPct; else d["moisture"] = nullptr;
  putNum(d, "temp", avgTemp, 1);
  putNum(d, "humidity", avgHum, 1);
  putNum(d, "soilRaw", avgRaw, 0);
  float vpd = calcVpd(avgTemp, avgHum);
  putNum(d, "vpd", vpd, 2);
  d["vpdStage"] = vpdStage(vpd);
  putNum(d, "dewPoint", calcDewPoint(avgTemp, avgHum), 1);
  putNum(d, "heatIndex", calcHeatIndex(avgTemp, avgHum), 1);

  JsonObject mm = d["minmax"].to<JsonObject>();
  putNum(mm, "tempMin", mmTemp.lo, 1); putNum(mm, "tempMax", mmTemp.hi, 1);
  putNum(mm, "humMin", mmHum.lo, 1);   putNum(mm, "humMax", mmHum.hi, 1);
  putNum(mm, "soilMin", mmSoil.lo, 0); putNum(mm, "soilMax", mmSoil.hi, 0);
  mm["since"] = (uint32_t)mmSince;

  d["dryRaw"] = dryRaw;
  d["wetRaw"] = wetRaw;
  d["threshold"] = alertThreshold;
  d["reportHour"] = reportHour;
  d["lastWatered"] = (uint32_t)lastWatered;
  d["now"] = timeValid() ? (uint32_t)time(nullptr) : 0;
  d["uptime"] = millis() / 1000;
  d["freeHeap"] = ESP.getFreeHeap();
  d["minHeap"] = ESP.getMinFreeHeap();
  d["maxAlloc"] = ESP.getMaxAllocHeap();
  d["freePsram"] = ESP.getFreePsram();
  d["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  d["ip"] = WiFi.localIP().toString();
  d["channel"] = WiFi.channel();
  d["telegram"] = tgEnabled();
  d["dhtOk"] = sensorOnline() && (sen.flags & GG_F_DHT_OK);
  d["dhtErrors"] = sen.dhtErrors;
  d["warmingUp"] = sensorOnline() && (sen.flags & GG_F_WARMING_UP);
  d["resetReason"] = ggResetText(resetReasonText(), ggLastCause);
  d["firmware"] = GG_BUILD_TEXT;
  d["firmwareState"] = ggOtaStateText();
  size_t cdAddr = 0, cdSize = 0;
  d["coredump"] = esp_core_dump_image_get(&cdAddr, &cdSize) == ESP_OK ? cdSize : 0;

  // sensor ESP32 (ESP-NOW)
  JsonObject s = d["sensor"].to<JsonObject>();
  s["online"] = sensorOnline();
  s["seenAgo"] = senSeenMs ? (long)((millis() - senSeenMs) / 1000) : -1L;
  if (senSeenMs) {
    char mac[18];
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X", senMac[0], senMac[1], senMac[2], senMac[3], senMac[4], senMac[5]);
    s["mac"] = mac;
    s["uptime"] = sen.uptime;
    s["txOk"] = sen.txOk;
    s["txFail"] = sen.txFail;
    s["lost"] = senLost;
    s["rescans"] = sen.rescans;
    s["fallbacks"] = sen.fallbacks;
    char b[9];
    snprintf(b, sizeof(b), "%08X", (unsigned)sen.build);
    s["build"] = b;
    s["probation"] = (bool)(sen.flags & GG_F_OTA_PENDING);
    s["climate"] = sen.sensorFlags & GG_S_SHT45 ? "SHT45" : "DHT22";
    s["soil"] = sen.sensorFlags & GG_S_STEMMA ? "STEMMA" : "analog";
    s["i2cRecoveries"] = sen.i2cRecoveries;
    s["channel"] = sen.channel;
    s["wifi"] = (bool)(sen.flags & GG_F_WIFI);
    if (sen.ip) s["ip"] = IPAddress(sen.ip).toString();
    s["oled"] = (bool)(sen.flags & GG_F_OLED_OK);
    s["freeHeap"] = sen.freeHeap;
    s["minHeap"] = sen.minHeap;
    s["maxAlloc"] = sen.maxAlloc;
    char cause[25] = {};
    memcpy(cause, sen.restartCause, sizeof(sen.restartCause));
    s["resetReason"] = ggResetText(resetText(sen.resetReason), cause);
    s["lastStage"] = sen.lastStage;
    s["lastUptime"] = sen.lastUptime;
    s["coredump"] = sen.coredump;
  }
  JsonObject dd = d["dht"].to<JsonObject>();   // DHT22 diagnostics: reads per result, last failure
  static const char *const DHT_TEXT[] = {"ok", "line stuck low", "no answer", "answer broke off", "data broke off", "checksum"};
  static const char *const DAR_TEXT[] = {"-", "pending", "helped", "did not help"};
  for (int i = 0; i < 6; i++) dd[DHT_TEXT[i]] = sen.dhtCount[i];
  dd["lastFail"] = sen.dhtLastFail == 0 || sen.dhtLastFail > 5 ? "-" : DHT_TEXT[sen.dhtLastFail];
  dd["lastFailAgo"] = sen.dhtLastFailAgo;
  dd["okAgo"] = sen.dhtOkAgo;
  dd["streak"] = sen.dhtStreak;
  dd["rests"] = sen.dhtRests;
  dd["autoRestart"] = DAR_TEXT[sen.darState <= 3 ? sen.darState : 0];
  dd["autoRestartAt"] = sen.darEpoch;

  // this camera (the dashboard is served by it, so the picture comes from the same address)
  JsonObject c = d["cam"].to<JsonObject>();
  c["online"] = true;
  c["ip"] = WiFi.localIP().toString();
  c["rssi"] = WiFi.RSSI();
  c["shot"] = (uint32_t)shot.t;
  c["bytes"] = (uint32_t)shot.len;
  c["w"] = shot.w;
  c["h"] = shot.h;
  c["refresh"] = CAM_SNAPSHOT_MAX_AGE_S;
  c["photoHour"] = CAM_PHOTO_HOUR;
  c["lastTg"] = (uint32_t)tgLastOk;
  c["tgQueue"] = tgPending;
  c["sd"] = sdOk;
  c["sensorOk"] = camOk;
  c["uptime"] = millis() / 1000;

  String out;
  serializeJson(doc, out);
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", out);
}

const char *const NO_SENSOR = "Sensor ESP not reachable (ESP-NOW)";

void handleCalibrate() {
  String type = server.arg("type");
  bool wet = type == "wet";
  if (!wet && type != "dry") return sendResult(false, "Unknown calibration type");
  uint8_t r;
  int16_t mv;
  if (!sensorCommand(wet ? GG_CMD_CAL_WET : GG_CMD_CAL_DRY, 0, r, mv)) return sendResult(false, NO_SENSOR);
  if (r == GG_RES_WARMING_UP) return sendResult(false, "Sensor still warming up, try again in a few seconds.");
  if (r == GG_RES_TOO_CLOSE)
    return sendResult(false, wet ? "Reading is too close to the dry value - is the sensor in wet soil?"
                                 : "Reading is too close to the wet value - is the sensor dry?");
  if (r != GG_RES_OK) return sendResult(false, "Sensor refused the calibration");
  if (wet) markWatered(false);
  sendResult(true, String("Calibrated: ") + (wet ? "100% = " : "0% = ") + String(mv) + " mV");
}

void handleResetMinMax() {
  uint8_t r;
  int16_t v;
  if (!sensorCommand(GG_CMD_RESET_MINMAX, 0, r, v)) return sendResult(false, NO_SENSOR);
  sendResult(r == GG_RES_OK, r == GG_RES_OK ? "Min/Max reset" : "Sensor refused");
}

void handleSettings() {
  if (server.hasArg("reportHour")) {
    reportHour = constrain(server.arg("reportHour").toInt(), -1, 23);
    saveSettings();
  }
  if (server.hasArg("threshold")) {
    int th = constrain(server.arg("threshold").toInt(), 5, 95);
    if (th != alertThreshold) {
      uint8_t r;
      int16_t v;
      if (!sensorCommand(GG_CMD_SET_THRESHOLD, th, r, v)) return sendResult(false, String("Report hour saved, threshold not: ") + NO_SENSOR);
    }
  }
  sendResult(true, "Settings saved");
}

// sensor joins the WiFi for `min` minutes so it can be updated over the air
void handleSensorOta() {
  int min = server.hasArg("min") ? constrain(server.arg("min").toInt(), 1, 60) : 10;
  uint8_t r;
  int16_t v;
  if (!sensorCommand(GG_CMD_OTA, min, r, v)) return sendResult(false, NO_SENSOR);
  sendResult(true, "Sensor joins the WiFi for " + String(min) + " min: pio run -e esp32dev -t upload");
}

void handleSensorRestart() {
  uint8_t r;
  int16_t v;
  if (!sensorCommand(GG_CMD_RESTART, 0, r, v)) return sendResult(false, NO_SENSOR);
  sendResult(true, "Sensor restarts");
}

// ----------------------------------------------------------------------------
//  Web server
// ----------------------------------------------------------------------------
const char CAM_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Green Guardian Cam</title>
<style>body{margin:0;padding:16px;font-family:system-ui,sans-serif;background:#0b140d;color:#e6f2e7;text-align:center}
img{max-width:100%;border-radius:12px;border:1px solid #24402a}a{color:#5fd068}
button{background:#2f7d38;color:#fff;border:0;border-radius:12px;padding:10px 14px;font-weight:600;margin:8px 4px;cursor:pointer}
table{margin:8px auto;border-collapse:collapse;text-align:left;font-size:.9rem}td{padding:4px 8px;border-bottom:1px solid #24402a}
td:last-child{color:#8fae94}input{width:60px;background:#0b140d;color:#e6f2e7;border:1px solid #24402a;border-radius:8px;padding:5px}
#info{color:#8fae94;font-size:.9rem}</style></head><body>
<h2>Green Guardian &middot; Tent Camera</h2><p><a href="/">&larr; Dashboard</a></p>
<img id="i" alt="no picture"><div id="info">loading...</div>
<button onclick="shot(1)">New picture</button>
<button onclick="fetch('/api/telegram-photo',{method:'POST'}).then(r=>r.json()).then(j=>alert(j.msg))">Send to Telegram</button>
<h3>Picture tuning</h3>
<table id="t"></table>
<button onclick="apply()">Apply + new picture</button>
<button onclick="if(confirm('Back to the sensor defaults? The camera restarts.'))fetch('/api/tune?reset=1').then(()=>setTimeout(()=>location.reload(),8000))">Reset</button>
<p><a href="/sd">Photos on the SD card</a> &middot; <a href="/status">Status</a></p>
<script>
const F=[['quality','0 to 63','JPEG compression, lower = better (file must stay below ~384 kB)'],
['sharpness','-1 to 7','-1 = sensor default, 0-6 = manual (higher = sharper), 7 = automatic'],
['gainceiling','0 to 6','max. gain 2x..128x, low = less noise but needs light'],
['ae_level','-2 to 2','exposure: darker .. brighter'],
['aec2','0 or 1','second auto-exposure algorithm of the sensor'],
['saturation','-2 to 2','colour strength'],['contrast','-2 to 2',''],['brightness','-2 to 2','']];
const $=id=>document.getElementById(id);
$('t').innerHTML=F.map(f=>`<tr><td>${f[0]}</td><td><input type="number" id="f_${f[0]}"></td><td>${f[1]}${f[2]?' &middot; '+f[2]:''}</td></tr>`).join('');
function fill(t){for(const f of F)$('f_'+f[0]).value=t[f[0]];}
function info(){fetch('/status').then(r=>r.json()).then(s=>{fill(s.tune);
 $('info').textContent=s.shot.width+'x'+s.shot.height+' \u00b7 '+Math.round(s.shot.bytes/1024)+' kB \u00b7 JPEG quality '+s.jpegQuality+' \u00b7 '+s.sensor;});}
function shot(fresh){$('info').textContent='taking picture...';const i=$('i');i.onload=info;i.onerror=()=>$('info').textContent='no picture';
 i.src='/snapshot.jpg?'+(fresh?'fresh=1&':'')+'t='+Date.now();}
function apply(){fetch('/api/tune?'+F.map(f=>f[0]+'='+encodeURIComponent($('f_'+f[0]).value)).join('&')).then(r=>r.json()).then(()=>shot(1));}
shot(0);
</script>
</body></html>)rawliteral";

void tuneJson(JsonObject t);

void sendJson(int code, const String &body) {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(code, "application/json", body);
}

void tuneJson(JsonObject t) {
  t["brightness"] = tune.brightness;
  t["contrast"] = tune.contrast;
  t["saturation"] = tune.saturation;
  t["ae_level"] = tune.ae_level;
  t["aec2"] = tune.aec2;
  t["gainceiling"] = tune.gainceiling;
  t["sharpness"] = tune.sharpness;
  t["quality"] = tune.quality;
}

// GET /api/tune                      -> current values
// GET /api/tune?sharpness=4&...      -> change, store and apply (takes effect with the next picture)
// GET /api/tune?reset=1              -> back to the driver defaults (restarts the camera)
void handleTune() {
  if (server.hasArg("reset")) {
    prefs.begin("ggcam", false);
    for (const char *k : {"tBri", "tCon", "tSat", "tAe", "tAec2", "tGc", "tSha", "tQ"}) prefs.remove(k);
    prefs.end();
    sendJson(200, "{\"ok\":true,\"msg\":\"Defaults restored - camera restarts\"}");
    delay(300);
    ggRestart("picture settings reset");
  }
  bool changed = false;
  auto take = [&](const char *key, int &v, int lo, int hi) {
    if (!server.hasArg(key)) return;
    v = constrain((int)server.arg(key).toInt(), lo, hi);
    changed = true;
  };
  take("brightness", tune.brightness, -2, 2);
  take("contrast", tune.contrast, -2, 2);
  take("saturation", tune.saturation, -2, 2);
  take("ae_level", tune.ae_level, -2, 2);
  take("aec2", tune.aec2, 0, 1);
  take("gainceiling", tune.gainceiling, 0, 6);
  take("sharpness", tune.sharpness, -1, 7);
  take("quality", tune.quality, 0, 63);
  if (changed) { saveTune(); applyTune(); }
  JsonDocument doc;
  doc["ok"] = true;
  doc["msg"] = changed ? "Saved" : "Current values";
  tuneJson(doc["tune"].to<JsonObject>());
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

void handleSnapshot() {
  if (server.hasArg("fresh") || !shotFresh()) capture();   // on failure the previous picture is served
  if (!shot.len) return sendJson(503, "{\"ok\":false,\"msg\":\"Camera not ready\"}");
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  // ~300 KB: with a time limit, a phone that stops reading mid-picture must not hold loop()
  server.setContentLength(shot.len);
  server.send(200, "image/jpeg", "");
  sendBounded((const char *)shot.buf, shot.len, 20000);
}

void handleStatus() {
  JsonDocument doc;
  JsonObject d = doc.to<JsonObject>();
  d["camera"] = camOk;
  d["sensor"] = sensorName;
  d["psram"] = psramFound();
  JsonObject s = d["shot"].to<JsonObject>();
  s["time"] = (uint32_t)shot.t;
  s["ageS"] = shot.len ? (millis() - shot.ms) / 1000 : 0;
  s["bytes"] = (uint32_t)shot.len;
  s["width"] = shot.w;
  s["height"] = shot.h;
  d["captureFails"] = captureFails;
  d["jpegQuality"] = jpegQ;               // in use now
  d["jpegQualityBest"] = tune.quality;    // best allowed (picture tuning)
  d["lastFramePct"] = lastFbPct;          // last frame in % of the driver's buffer
  d["qualitySteps"] = qualitySteps;       // frames that were too big since boot
  tuneJson(d["tune"].to<JsonObject>());
  d["photoHour"] = CAM_PHOTO_HOUR;
  d["telegram"] = tgEnabled();
  d["tgLastOk"] = (uint32_t)tgLastOk;
  d["tgLastResult"] = tgLastResultText();
  JsonObject sd = d["sd"].to<JsonObject>();
  sd["mounted"] = sdOk;
  if (sdOk) {
    sd["totalMB"] = (uint32_t)(SD_MMC.totalBytes() / (1024 * 1024));
    sd["usedMB"] = (uint32_t)(SD_MMC.usedBytes() / (1024 * 1024));
  }
  sd["savedSinceBoot"] = sdSaved;
  sd["lastFile"] = sdLastFile;
  d["now"] = timeValid() ? (uint32_t)time(nullptr) : 0;
  d["uptime"] = millis() / 1000;
  d["rssi"] = WiFi.RSSI();
  d["ip"] = WiFi.localIP().toString();
  d["freeHeap"] = ESP.getFreeHeap();
  d["minHeap"] = ESP.getMinFreeHeap();
  d["maxAlloc"] = ESP.getMaxAllocHeap();
  d["freePsram"] = ESP.getFreePsram();
  d["resetReason"] = ggResetText(resetReasonText(), ggLastCause);
  d["firmware"] = GG_BUILD_TEXT;
  d["firmwareState"] = ggOtaStateText();
  JsonObject tg = d["tgWorker"].to<JsonObject>();   // Telegram task: outbox + long polling
  tg["reachable"] = (bool)tgReachable;
  tg["queued"] = tgPending;
  tg["sent"] = tgSentCount;
  tg["dropped"] = tgDroppedCount;
  tg["pollConnects"] = tgPollConnects;
  tg["pollAnswers"] = tgPollAnswers;
  tg["pollErrors"] = tgPollErrors;
  tg["pollLastOk"] = (uint32_t)tgPollLastOk;
  tg["pollOpen"] = (bool)tgPollOpen;
  tg["taskBeatAgoMs"] = max<int32_t>(0, (int32_t)(millis() - tgTaskBeat));
  tg["taskStackFree"] = tgTask ? uxTaskGetStackHighWaterMark(tgTask) : 0;
  String out;
  serializeJsonPretty(doc, out);
  sendJson(200, out);
}

void handleEvents() {
  GgEvent *copy = evCopy;
  int n = eventsCopy(copy, EV_N);
  JsonDocument doc;
  JsonArray a = doc.to<JsonArray>();
  for (int i = 0; i < n; i++) {
    JsonObject o = a.add<JsonObject>();
    o["t"] = copy[i].t;
    o["up"] = copy[i].up;
    o["text"] = copy[i].text;
  }
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

void handleTelegramPhoto() {
  if (!tgEnabled()) return sendJson(400, "{\"ok\":false,\"msg\":\"Telegram is not configured (config.h)\"}");
  tgRequested = true;
  sendJson(200, "{\"ok\":true,\"msg\":\"Photo is on its way to Telegram\"}");
}

// File names on the card are generated by saveShotToSd(); accept only that pattern.
bool safeName(const String &n) {
  if (n.length() < 5 || n.length() > 40 || !n.endsWith(".jpg")) return false;
  for (char ch : n) if (!isalnum((unsigned char)ch) && ch != '-' && ch != '_' && ch != '.') return false;
  return n.indexOf("..") < 0;
}

void handleSdList() {
  if (!mountSd()) return server.send(200, "text/html", "<p>No SD card.</p>");
  File dir = SD_MMC.open(CAM_SD_DIR);
  String out = "<!DOCTYPE html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<body style='font-family:system-ui;background:#0b140d;color:#e6f2e7'><h3>Photos on the SD card</h3>";
  int count = 0;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String n = f.name();
    n = n.substring(n.lastIndexOf('/') + 1);
    if (!f.isDirectory() && safeName(n)) {
      out += "<a style='color:#5fd068' href='/sd/file?name=" + n + "'>" + n + "</a> (" + String(f.size() / 1024) + " kB)<br>";
      count++;
    }
    f.close();
    feedWdt();
  }
  out += "<p>" + String(count) + " photos</p>";
  server.setContentLength(out.length());
  server.send(200, "text/html", "");
  sendBounded(out.c_str(), out.length(), 10000);
}

void handleSdFile() {
  String n = server.arg("name");
  if (!safeName(n) || !mountSd()) return server.send(404, "text/plain", "not found");
  File f = SD_MMC.open(String(CAM_SD_DIR) + "/" + n, FILE_READ);
  if (!f) return server.send(404, "text/plain", "not found");
  server.setContentLength(f.size());
  server.send(200, "image/jpeg", "");
  static uint8_t buf[4096];
  uint32_t t0 = millis();
  for (int r; (r = f.read(buf, sizeof(buf))) > 0;) {   // at most 30 s for the whole file
    feedWdt();
    uint32_t used = millis() - t0;
    if (used >= 30000 || !sendBounded((const char *)buf, r, 30000 - used)) break;
  }
  f.close();
}

void setupWeb() {
  server.on("/", HTTP_GET, [] {   // 17 KB: time limit like /history, see sendBounded()
    server.setContentLength(sizeof(INDEX_HTML) - 1);
    server.send(200, "text/html", "");
    sendBounded(INDEX_HTML, sizeof(INDEX_HTML) - 1, 15000);
  });
  server.on("/cam", HTTP_GET, [] { server.send_P(200, "text/html", CAM_HTML); });
  server.on("/data", HTTP_GET, handleData);
  server.on("/history", HTTP_GET, handleHistory);
  server.on("/coredump", HTTP_GET, handleCoreDump);
  server.on("/api/calibrate", HTTP_POST, handleCalibrate);
  server.on("/api/reset-minmax", HTTP_POST, handleResetMinMax);
  server.on("/api/settings", HTTP_POST, handleSettings);
  server.on("/api/watered", HTTP_POST, handleWatered);
  server.on("/api/telegram-test", HTTP_POST, handleTelegramTest);
  server.on("/api/sensor-ota", HTTP_POST, handleSensorOta);
  server.on("/api/sensor-restart", HTTP_POST, handleSensorRestart);
  server.on("/snapshot.jpg", HTTP_GET, handleSnapshot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/events", HTTP_GET, handleEvents);
  server.on("/api/tune", HTTP_ANY, handleTune);
  server.on("/api/telegram-photo", HTTP_POST, handleTelegramPhoto);
  server.on("/sd", HTTP_GET, handleSdList);
  server.on("/sd/file", HTTP_GET, handleSdFile);
  server.onNotFound([] { server.send(404, "text/plain", "404 - nothing growing here"); });
  server.begin();
}

// ----------------------------------------------------------------------------
//  WiFi
// ----------------------------------------------------------------------------
void setupWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setSleep(false);   // ESP-NOW packets from the sensor must not be missed
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);
  if (WiFi.status() == WL_CONNECTED) Serial.printf("WiFi connected: http://%s\n", WiFi.localIP().toString().c_str());
  else Serial.println("WiFi not connected yet - retrying in the background");
}

void maintainWifi() {
  static uint32_t lostSince = 0, lastTry = 0;
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (lostSince) logEvent("WiFi back after %lu s", (unsigned long)((now - lostSince) / 1000));
    lostSince = 0;
    return;
  }
  if (!lostSince) { lostSince = now; lastTry = now; logEvent("WiFi lost"); }
  if (now - lastTry >= 20000) {                       // retry every 20 s
    lastTry = now;
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
  if (now - lostSince >= 10UL * 60UL * 1000UL) {      // 10 min without WiFi -> full restart
    ggRestart("WiFi down 10 min");
  }
}

// ----------------------------------------------------------------------------
//  Setup / loop
// ----------------------------------------------------------------------------
// mbedTLS allocator: blocks from 1 KB on (the 16 KB record buffers) in PSRAM, small ones stay
// internal (faster). Same effect as IDF's CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC.
static void *tlsCalloc(size_t n, size_t size) {
  if (size && n > SIZE_MAX / size) return nullptr;
  void *p = n * size >= 1024 ? heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
  return p ? p : heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
static void tlsFree(void *p) { heap_caps_free(p); }

// A rolled-back update is reported once (the bootloader started the previous firmware again).
void otaBootCheck() {
  const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
  prefs.begin("ggcam", false);
  uint32_t seen = prefs.getUInt("rbSeen", 0);
  if (bad && seen != bad->address) {
    logEvent("Update rolled back: new firmware did not start properly");
    prefs.putUInt("rbSeen", bad->address);
  } else if (!bad && seen) {
    prefs.remove("rbSeen");
  }
  prefs.end();
}

void setup() {
  pinMode(PIN_FLASH_LED, OUTPUT);
  digitalWrite(PIN_FLASH_LED, LOW);
  pinMode(PIN_STATUS_LED, OUTPUT);
  digitalWrite(PIN_STATUS_LED, HIGH);   // off

  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Green Guardian (tent camera + hub) ===");
  ggRestartCauseLoad();
  ggOtaBegin();
  // TLS buffers (~40 KB per connection) in PSRAM instead of the scarce internal RAM; must be set
  // before the first TLS connection
  if (psramFound()) mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree);
  Serial.printf("Reset reason: %s %s\n", resetReasonText(), ggLastCause);

  prefs.begin("ggcam", true);
  lastPhotoKey = prefs.getInt("photoKey", 0);
  prefs.end();
  loadGrowSettings();
  fsOk = LittleFS.begin(true);   // formats the partition on first use
  if (!fsOk) Serial.println("LittleFS mount failed - history won't survive restarts");
  loadHistory();
  loadEvents();
  logEvent("Start: %s", ggResetText(resetReasonText(), ggLastCause).c_str());
  otaBootCheck();
  ggBeforeRestart = [] { saveHistory(); saveEvents(); };

  camOk = initCamera();
  Serial.printf("Camera: %s (%s)\n", camOk ? "ok" : "FAILED", sensorName);
  if (camOk) { loadTune(); applyTune(); }

  setupWifi();
  setupNow();
  configTzTime(TZ_INFO, NTP_SERVER);

  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {                                   // the upload blocks loop() for a while
    wdtPause();
    logEvent("Firmware update started");
    saveHistory();
    saveEvents();
  });
  ArduinoOTA.onEnd([] {
    ggRestartNote("OTA update");
    logEvent("Firmware update received");
    saveEvents();
  });
  ArduinoOTA.onError([](ota_error_t) { wdtResume(); });    // aborted update: watchdog back on
  ArduinoOTA.begin();
  MDNS.addService("http", "tcp", 80);

  setupWeb();

  esp_task_wdt_init(WDT_TIMEOUT_S, true);
  wdtResume();
  startTelegram();                    // after the watchdog setup: the task registers with it
}

// Heap guard: if internal RAM gets that low or fragmented, restart cleanly (settings, history
// and the photo counter are in flash, nothing is lost).
void checkHeap() {
  if (ESP.getFreeHeap() < 30000 || ESP.getMaxAllocHeap() < 16000) {
    Serial.printf("Low heap (free %u, block %u) - restarting\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    saveHistory();
    ggRestart("low heap");   // (history + event log are saved first)
  }
}

void loop() {
  static uint32_t tWifi = 0, tDaily = 0, tCamRetry = 0, tHeap = 0, tHist = 0, tWater = 0, tSec = 0, tCamCheck = 0, tEv = 0;
  static bool sdTried = false, histSeeded = false, evTimesFixed = false;
  uint32_t now = millis();

  feedWdt();
  server.handleClient();
  ArduinoOTA.handle();
  handleSensor();
  tgProcessInbox();

  if (now - tWifi >= 10000) {
    tWifi = now;
    maintainWifi();
    checkAlerts();
    checkSensorLink();
  }
  if (now - tDaily >= 30000) { tDaily = now; checkDailyPhoto(); checkDailyReport(); }
  if (now - tWater >= 30000) { tWater = now; checkWatering(); }
  if (now - tHeap >= 60000) { tHeap = now; checkHeap(); }
  // one point every 5 min; the first one as soon as the sensor delivers averaged values
  if ((!histSeeded && sensorReady()) || (histSeeded && now - tHist >= HIST_INTERVAL_MS)) {
    tHist = now; histSeeded = true; recordHistory();
    saveHistory();                    // every point: a power cut loses nothing
  }
  if (evDirty && now - tEv >= 10000) { tEv = now; saveEvents(); }
  if (now - tSec >= 1000) {
    tSec = now;
    if (!evTimesFixed && timeValid()) { evTimesFixed = true; eventsFixTimes(); }
    // a new firmware confirms itself once WiFi works; otherwise the bootloader goes back
    if (ggOtaCheck(WiFi.status() == WL_CONNECTED && now > 30000)) logEvent("New firmware confirmed");
    // the Telegram task registers with the watchdog; this is a second line of defence
    // (signed: the task runs on the other core and may have stamped a time after `now`)
    if (tgTask && (int32_t)(millis() - tgTaskBeat) > (int32_t)(5UL * 60UL * 1000UL)) ggRestart("Telegram task stuck");
  }
  // camera self-test: a picture at least every 30 min, so a hung camera is found (and
  // restarted) long before the daily photo
  if (camOk && (!shot.len || now - shot.ms > 30UL * 60UL * 1000UL) && now - tCamCheck >= 60000) {
    tCamCheck = now;
    capture();
  }
  // SD card only after the network is up: formatting an unreadable card can take a while
  // and must not keep the camera off the network.
  if (!sdTried && now > 15000) {
    sdTried = true;
    if (!mountSd()) Serial.println("No SD card - photos are only sent, not stored");
  }
  if (tgRequested) { tgRequested = false; photoJob("Tent photo"); }

  // camera did not start (loose ribbon cable?) -> try again every minute
  if (!camOk && now - tCamRetry >= 60000) {
    tCamRetry = now;
    camOk = initCamera();
    if (camOk) { loadTune(); applyTune(); }
  }

  delay(2);   // let the idle task run -> cooler chip
}
