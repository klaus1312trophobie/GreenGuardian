// =============================================================================
//  Green Guardian – Cannabis grow monitor for ESP32
//  DHT22 (temp/humidity) + capacitive soil moisture sensor + 0.96" SSD1306 OLED
//  Web dashboard, Telegram bot, 10 s rolling averages, min/max, 24 h history
//  Optional tent camera (second ESP32-CAM, firmware in cam/) shown in the dashboard
// =============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_adc_cal.h>
#include <esp_attr.h>
#include <esp_core_dump.h>
#include <esp_spi_flash.h>
#include <hal/cpu_hal.h>
#include <soc/gpio_struct.h>
#include <lwip/sockets.h>
#include <errno.h>
#include <WiFiClientSecure.h>
#include <UniversalTelegramBot.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <time.h>
#include <algorithm>

#include "config.h"
#include "cam_link.h"
#include "webpage.h"

// ----------------------------------------------------------------------------
//  Hardware / services
// ----------------------------------------------------------------------------
DHT dht(PIN_DHT, DHT22);
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
WebServer server(80);
const char *resetReasonText();
WiFiClientSecure tgClient;
UniversalTelegramBot bot(TELEGRAM_BOT_TOKEN, tgClient);
Preferences prefs;

bool oledOk = false;
bool apActive = false;
bool bootMsgSent = false;

// ----------------------------------------------------------------------------
//  Crash diagnostics: which part of loop() was running when the chip reset. Kept in RTC
//  memory, which survives a watchdog / crash reset (not a power cut). Shown in /data.
// ----------------------------------------------------------------------------
RTC_NOINIT_ATTR uint32_t bcMagic, bcStage, bcUptime;
constexpr uint32_t BC_MAGIC = 0x42435331;
uint32_t lastStage = 0, lastUptime = 0;   // values from before the last reset
inline void stage(uint32_t s) { bcStage = s; bcUptime = millis() / 1000; }

// ----------------------------------------------------------------------------
//  Rolling 10 s average (1 sample per second)
// ----------------------------------------------------------------------------
constexpr int AVG_N = 10;

struct Ring {
  float v[AVG_N];
  int idx = 0;
  Ring() { for (auto &x : v) x = NAN; }
  void push(float x) { v[idx] = x; idx = (idx + 1) % AVG_N; }
  float avg() const {
    float s = 0; int n = 0;
    for (float x : v) if (!isnan(x)) { s += x; n++; }
    return n ? s / n : NAN;
  }
};

struct MinMax {
  float lo = NAN, hi = NAN;
  void add(float x) {
    if (isnan(x)) return;
    if (isnan(lo) || x < lo) lo = x;
    if (isnan(hi) || x > hi) hi = x;
  }
  void reset() { lo = hi = NAN; }
};

Ring tempRing, humRing, rawRing;
MinMax mmTemp, mmHum, mmSoil;
time_t mmSince = 0;

int samples = 0;
uint32_t dhtErrors = 0;
float avgTemp = NAN, avgHum = NAN, avgRaw = NAN;
int soilPct = -1;

// ----------------------------------------------------------------------------
//  Settings (persisted)
// ----------------------------------------------------------------------------
// Soil calibration in millivolts (analogReadMilliVolts, eFuse-corrected). Older firmware
// stored raw ADC counts under "dry"/"wet"; those keys are left untouched and converted
// once to mV ("dryMv"/"wetMv") with the same characterisation analogReadMilliVolts uses.
int dryRaw = DEFAULT_DRY_RAW;   // mV
int wetRaw = DEFAULT_WET_RAW;   // mV
int alertThreshold = DEFAULT_ALERT_THRESHOLD;
int reportHour = DEFAULT_REPORT_HOUR;   // -1 = daily report off
time_t lastWatered = 0;
int lastReportKey = 0;                  // year*1000 + yday of last daily report

// ----------------------------------------------------------------------------
//  24 h history: one point every 5 minutes
// ----------------------------------------------------------------------------
constexpr uint32_t HEAP_MIN_FREE = 25000;   // restart below this many free bytes
constexpr uint32_t HEAP_MIN_BLOCK = 12000;  // ...or if the largest free block shrinks below this
constexpr int HIST_N = 288;
constexpr uint32_t HIST_INTERVAL_MS = 5UL * 60UL * 1000UL;
constexpr int16_t NO_VAL = INT16_MIN;

struct HistPoint { uint32_t t; int16_t soil; int16_t temp10; int16_t hum10; };
HistPoint hist[HIST_N];
int histHead = 0, histCount = 0;

// ----------------------------------------------------------------------------
//  Alert state
// ----------------------------------------------------------------------------
bool dryAlertActive = false;
uint32_t dryAlertLastMs = 0;
constexpr uint32_t DRY_REMINDER_MS = 6UL * 3600UL * 1000UL;  // remind every 6 h
bool hotAlertActive = false, coldAlertActive = false;

// Watering detection: soil % every 30 s over the last 3 minutes
int waterWindow[6];
int waterWindowIdx = 0, waterWindowCount = 0;

// ----------------------------------------------------------------------------
//  Tent camera link (cam/): the camera broadcasts a UDP heartbeat, we remember
//  where it is and what it last did. The browser loads the picture directly
//  from the camera, so no image data passes through this ESP32.
// ----------------------------------------------------------------------------
WiFiUDP camUdp;
struct CamLink {
  IPAddress ip;
  bool known = false;        // a camera has been seen at some point (IP is kept in flash)
  uint32_t seenMs = 0;       // millis() of the last heartbeat, 0 = not seen since boot
  int rssi = 0;
  uint32_t shot = 0, bytes = 0, lastTg = 0, uptime = 0;
  int w = 0, h = 0, refresh = CAM_SNAPSHOT_MAX_AGE_S, photoHour = CAM_PHOTO_HOUR;
  bool sd = false, sensorOk = false;
} cam;

bool camOnline() { return cam.seenMs && millis() - cam.seenMs < CAM_OFFLINE_AFTER_S * 1000UL; }

void pollCamLink() {
  int len = camUdp.parsePacket();
  if (len <= 0) return;
  char buf[300];
  int n = camUdp.read(buf, sizeof(buf) - 1);
  IPAddress from = camUdp.remoteIP();
  camUdp.flush();
  if (n <= 0) return;
  buf[n] = 0;
  JsonDocument doc;
  if (deserializeJson(doc, buf) || doc["m"] != CAM_LINK_MAGIC) return;
  if (!cam.known || cam.ip != from) {          // remember the camera across restarts
    prefs.begin("guardian", false);
    prefs.putUInt("camIp", (uint32_t)from);
    prefs.end();
  }
  cam.ip = from;
  cam.known = true;
  cam.seenMs = millis() ? millis() : 1;
  cam.rssi = doc["rssi"] | 0;
  cam.uptime = doc["up"] | 0;
  cam.shot = doc["shot"] | 0;
  cam.bytes = doc["bytes"] | 0;
  cam.w = doc["w"] | 0;
  cam.h = doc["h"] | 0;
  cam.refresh = doc["refresh"] | CAM_SNAPSHOT_MAX_AGE_S;
  cam.photoHour = doc["hour"] | CAM_PHOTO_HOUR;
  cam.lastTg = doc["tg"] | 0;
  cam.sd = doc["sd"] | false;
  cam.sensorOk = doc["ok"] | false;
}

// Asks the camera to take a picture and send it to Telegram itself (it answers at once
// and does the work afterwards, so this never blocks for long).
bool camRequestPhoto() {
  if (!camOnline()) return false;
  uint32_t prev = bcStage;
  stage(50);
  WiFiClient c;
  if (!c.connect(cam.ip, 80, 1500)) { stage(prev); return false; }
  stage(51);
  c.print("POST /api/telegram-photo HTTP/1.1\r\nHost: " CAM_HOSTNAME "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  c.setTimeout(3);                       // seconds
  String status = c.readStringUntil('\n');
  c.stop();
  stage(prev);
  return status.indexOf(" 200") > 0;
}

// ----------------------------------------------------------------------------
//  Helpers
// ----------------------------------------------------------------------------
bool timeValid() { return time(nullptr) > 1700000000; }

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

int rawToPct(float raw) {
  if (isnan(raw)) return -1;
  float span = (float)dryRaw - (float)wetRaw;
  if (fabsf(span) < 1) return -1;
  float p = ((float)dryRaw - raw) * 100.0f / span;
  return constrain((int)lroundf(p), 0, 100);
}

// Like rawToPct, but the shown % only moves once the value is clearly past the
// rounding edge, so it does not flicker between two neighbouring numbers.
int rawToPctSteady(float raw, int prev) {
  int p = rawToPct(raw);
  if (p < 0 || prev < 0 || abs(p - prev) >= 2) return p;
  float span = (float)dryRaw - (float)wetRaw;
  float exact = ((float)dryRaw - raw) * 100.0f / span;
  return fabsf(exact - prev) > 0.8f ? p : prev;
}

// ADC counts (12 bit, 11 dB) -> mV, same eFuse characterisation as analogReadMilliVolts
int countsToMv(int counts) {
  esp_adc_cal_characteristics_t chars;
  esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_11, ADC_WIDTH_BIT_12, 1100, &chars);
  return (int)esp_adc_cal_raw_to_voltage(constrain(counts, 0, 4095), &chars);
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

float calcHeatIndex(float t, float rh) {
  if (isnan(t) || isnan(rh)) return NAN;
  return dht.computeHeatIndex(t, rh, false);
}

const char *vpdStage(float v) {
  if (isnan(v)) return "--";
  if (v < 0.4f) return "too low - mold risk";
  if (v < 0.8f) return "seedlings / clones";
  if (v < 1.2f) return "vegetative sweet spot";
  if (v < 1.6f) return "flowering sweet spot";
  return "too high - plants stressed";
}

// ----------------------------------------------------------------------------
//  Persistence
// ----------------------------------------------------------------------------
void loadSettings() {
  prefs.begin("guardian", true);
  dryRaw = prefs.isKey("dryMv") ? prefs.getInt("dryMv") : countsToMv(prefs.getInt("dry", DEFAULT_DRY_RAW));
  wetRaw = prefs.isKey("wetMv") ? prefs.getInt("wetMv") : countsToMv(prefs.getInt("wet", DEFAULT_WET_RAW));
  alertThreshold = prefs.getInt("thresh", DEFAULT_ALERT_THRESHOLD);
  reportHour = prefs.getInt("repHour", DEFAULT_REPORT_HOUR);
  lastWatered = prefs.getULong("watered", 0);
  lastReportKey = prefs.getInt("repKey", 0);
  mmTemp.lo = prefs.getFloat("tLo", NAN); mmTemp.hi = prefs.getFloat("tHi", NAN);
  mmHum.lo  = prefs.getFloat("hLo", NAN); mmHum.hi  = prefs.getFloat("hHi", NAN);
  mmSoil.lo = prefs.getFloat("sLo", NAN); mmSoil.hi = prefs.getFloat("sHi", NAN);
  mmSince = prefs.getULong("mmSince", 0);
  uint32_t camIp = prefs.getUInt("camIp", 0);
  prefs.end();
  if (camIp) { cam.ip = IPAddress(camIp); cam.known = true; }
}

void saveSettings() {
  prefs.begin("guardian", false);
  prefs.putInt("dryMv", dryRaw);
  prefs.putInt("wetMv", wetRaw);
  prefs.putInt("thresh", alertThreshold);
  prefs.putInt("repHour", reportHour);
  prefs.putULong("watered", lastWatered);
  prefs.putInt("repKey", lastReportKey);
  prefs.end();
}

void saveMinMax() {
  prefs.begin("guardian", false);
  prefs.putFloat("tLo", mmTemp.lo); prefs.putFloat("tHi", mmTemp.hi);
  prefs.putFloat("hLo", mmHum.lo);  prefs.putFloat("hHi", mmHum.hi);
  prefs.putFloat("sLo", mmSoil.lo); prefs.putFloat("sHi", mmSoil.hi);
  prefs.putULong("mmSince", mmSince);
  prefs.end();
}

// ----------------------------------------------------------------------------
//  Telegram
// ----------------------------------------------------------------------------
bool tgEnabled() { return strlen(TELEGRAM_BOT_TOKEN) > 10 && strlen(TELEGRAM_CHAT_ID) > 0; }

// Loop watchdog: a TLS call to Telegram can take a while (DNS 15 s + connect + handshake),
// so the timeout is generous; it only fires if the loop is really stuck.
constexpr uint32_t WDT_TIMEOUT_S = 90;
void feedWdt() { esp_task_wdt_reset(); }

// Internet outage (WiFi up, Telegram unreachable): back off instead of blocking the loop
// with a full connect timeout every 8 s.
uint8_t tgFailures = 0;
uint32_t tgRetryAt = 0;
bool tgBackingOff() { return tgFailures >= 2 && (int32_t)(millis() - tgRetryAt) < 0; }
void tgResult(bool ok) {
  if (ok) { tgFailures = 0; return; }
  if (tgFailures < 10) tgFailures++;
  uint32_t wait = min<uint32_t>(8000UL << min<uint8_t>(tgFailures, 5), 180000UL);  // 16 / 32 / 64 / 128 / 180 s
  tgRetryAt = millis() + wait;
}

// Single-shot send: bot.sendMessage() re-POSTs for up to 8 s when the reply is slow
// (weak WiFi), which delivered the same message 2-3 times.
bool tgSendTo(const String &chatId, const String &msg, const char *parseMode = "HTML") {
  feedWdt();
  JsonDocument doc;
  JsonObject payload = doc.to<JsonObject>();
  payload["chat_id"] = chatId;
  payload["text"] = msg;
  if (strlen(parseMode)) payload["parse_mode"] = parseMode;
  uint32_t prev = bcStage;
  stage(40);
  String response = bot.sendPostToTelegram(bot.buildCommand("sendMessage"), payload);
  stage(41);
  tgClient.stop();
  stage(prev);
  feedWdt();
  bool ok = bot.checkForOkResponse(response);
  tgResult(ok || response.length() > 0);   // any answer means the internet works
  return ok;
}

// Returns the real result (Telegram confirmed delivery); used by the dashboard test button.
bool tgSendChecked(const String &msg) {
  if (!tgEnabled() || WiFi.status() != WL_CONNECTED) return false;
  return tgSendTo(TELEGRAM_CHAT_ID, msg);
}

// Fire-and-forget for alerts/reports: never retry, a lost reply usually still means delivered.
// Returns false only if nothing was attempted (no WiFi / internet known down), so alerts retry later.
bool tgSend(const String &msg) {
  if (!tgEnabled() || WiFi.status() != WL_CONNECTED || tgBackingOff()) return false;
  tgSendTo(TELEGRAM_CHAT_ID, msg);
  return true;
}

String statusReport(const char *title) {
  float vpd = calcVpd(avgTemp, avgHum);
  String s = "🌿 <b>" + String(title) + "</b>\n\n";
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

void pollTelegram() {
  if (!tgEnabled() || WiFi.status() != WL_CONNECTED || tgBackingOff()) return;
  feedWdt();
  // getUpdates() returns 0 on errors too, so connect here first to know if Telegram is
  // reachable at all (the library reuses an open connection).
  stage(30);
  bool reachable = tgClient.connected() || tgClient.connect("api.telegram.org", 443);
  tgResult(reachable);
  if (!reachable) { stage(34); tgClient.stop(); feedWdt(); return; }
  stage(31);
  int n = bot.getUpdates(bot.last_message_received + 1);
  for (int round = 0; n; round++) {
    feedWdt();
    stage(32);
    for (int i = 0; i < n; i++) {
      telegramMessage &m = bot.messages[i];
      if (m.chat_id != TELEGRAM_CHAT_ID) {
        tgSendTo(m.chat_id, "🚫 This is a private grow. Your chat ID is: " + m.chat_id, "");
        continue;
      }
      String cmd = m.text;
      cmd.trim();
      if (cmd.startsWith("/status")) {
        tgSend(statusReport("Grow Status"));
      } else if (cmd.startsWith("/watered")) {
        markWatered(false);
        tgSend("🚿 Watering logged. 💚");
      } else if (cmd.startsWith("/photo")) {
        // on success the camera sends the picture itself - no extra message needed
        if (!camRequestPhoto()) tgSend("📷 The tent camera is offline.");
      } else {
        String help = "🌿 <b>Green Guardian</b>\n\n"
                      "/status – current values\n"
                      "/watered – log a watering\n"
                      "/photo – picture from the tent camera\n"
                      "/help – this message\n\n"
                      "Dashboard: http://" + WiFi.localIP().toString() + "  or  http://" HOSTNAME ".local";
        tgSend(help);
      }
    }
    // bounded: never get stuck in here. Only fetch more if they will be handled too,
    // getUpdates() already marks them as read.
    stage(33);
    n = round < 4 ? bot.getUpdates(bot.last_message_received + 1) : 0;
  }
  stage(34);
  tgClient.stop();   // frees ~40 KB of TLS buffers until the next poll
  feedWdt();
}

// ----------------------------------------------------------------------------
//  Sensors
// ----------------------------------------------------------------------------
// 32 reads in mV spread over ~6 ms, sorted; the 8 lowest and 8 highest are dropped and the
// middle half is averaged (robust against ADC noise and WiFi TX ripple on the supply).
// GPIO34 is on ADC1, so WiFi does not block or corrupt the reading (that only hits ADC2).
int readSoilRaw() {
  constexpr int N = 32, CUT = 8;
  int v[N];
  for (int i = 0; i < N; i++) { v[i] = analogReadMilliVolts(PIN_SOIL); delayMicroseconds(200); }
  std::sort(v, v + N);
  int sum = 0;
  for (int i = CUT; i < N - CUT; i++) sum += v[i];
  return sum / (N - 2 * CUT);
}

// Exponential moving average for the shown soil value (~20 s time constant at 1 sample/s).
// Soil moisture changes slowly, so this only removes jitter; watering still shows within a minute.
constexpr float SOIL_EMA_ALPHA = 0.05f;
float soilEma = NAN;

// Outlier filter: a sample that jumps further than maxJump from the last accepted one is
// dropped, unless the new level holds for SPIKE_CONFIRM samples in a row (real change,
// e.g. watering or the light switching on).
constexpr int SPIKE_CONFIRM = 3;
struct SpikeFilter {
  float last = NAN, candidate = NAN;
  int pending = 0;
  bool accept(float x, float maxJump) {
    if (isnan(last) || fabsf(x - last) <= maxJump) { last = x; pending = 0; return true; }
    // the new level only counts if the outliers agree with each other
    if (pending && fabsf(x - candidate) <= maxJump) pending++;
    else { candidate = x; pending = 1; }
    if (pending >= SPIKE_CONFIRM) { last = x; pending = 0; return true; }
    return false;
  }
};
SpikeFilter tempFilter, humFilter, rawFilter;

// Failed / implausible DHT reads keep the last good values; only after this long without
// a single good reading do the values go to "--".
constexpr uint32_t DHT_HOLD_MS = 60000;
uint32_t dhtLastOkMs = 0;
uint32_t dhtFailStreak = 0;

// ----------------------------------------------------------------------------
//  DHT22 read with a failure reason. Same protocol and timing as the Adafruit library
//  (which only says "failed"), so a dropout shows *how* the sensor failed:
//  line stuck low / no answer at all / answer breaks off / garbled data.
// ----------------------------------------------------------------------------
enum DhtResult : uint8_t { DHT_OK, DHT_BUS_LOW, DHT_NO_ACK, DHT_ACK_BROKEN, DHT_BIT_TIMEOUT, DHT_CHECKSUM, DHT_RESULTS };
const char *const DHT_RESULT_TEXT[DHT_RESULTS] = {"ok", "line stuck low", "no answer", "answer broke off",
                                                   "data broke off", "checksum"};
uint32_t dhtResultCount[DHT_RESULTS];
uint8_t dhtLastFail = DHT_OK;
uint32_t dhtLastFailMs = 0;
float dhtT = NAN, dhtH = NAN;        // last read, reused in between (the DHT22 needs 2 s between reads)
uint32_t dhtReadMs = 0;
bool dhtReadOnce = false;

static inline int IRAM_ATTR dhtLevel() {
  return PIN_DHT < 32 ? (GPIO.in >> (PIN_DHT & 31)) & 1 : (GPIO.in1.val >> (PIN_DHT & 31)) & 1;
}

// Waits while the line is at `level`; returns the time in CPU cycles, or -1 after `limit` cycles.
static int32_t IRAM_ATTR dhtWhile(int level, uint32_t limit) {
  uint32_t start = cpu_hal_get_cycle_count();
  while (dhtLevel() == level)
    if (cpu_hal_get_cycle_count() - start > limit) return -1;
  return cpu_hal_get_cycle_count() - start;
}

// Timing-critical part (sensor answer + 40 bits, ~5 ms), from IRAM with interrupts off.
static uint8_t IRAM_ATTR dhtReadBits(uint8_t *data, uint32_t cyclesPerUs) {
  uint8_t res = DHT_OK;
  portDISABLE_INTERRUPTS();
  // the sensor answers 20-200 us after the start signal with 80 us low + 80 us high
  if (dhtWhile(HIGH, 300 * cyclesPerUs) < 0) res = DHT_NO_ACK;
  else if (dhtWhile(LOW, 200 * cyclesPerUs) < 0 || dhtWhile(HIGH, 200 * cyclesPerUs) < 0) res = DHT_ACK_BROKEN;
  else {
    for (int i = 0; i < 40; i++) {   // each bit: 50 us low, then 26-28 us high (0) or 70 us high (1)
      int32_t lo = dhtWhile(LOW, 200 * cyclesPerUs);
      int32_t hi = lo < 0 ? -1 : dhtWhile(HIGH, 200 * cyclesPerUs);
      if (hi < 0) { res = DHT_BIT_TIMEOUT; break; }
      data[i / 8] = (data[i / 8] << 1) | (hi > lo ? 1 : 0);
    }
  }
  portENABLE_INTERRUPTS();
  return res;
}

uint8_t dhtRead(float &t, float &h) {
  t = h = NAN;
  pinMode(PIN_DHT, INPUT_PULLUP);    // release the line, the pull-up must lift it
  delay(1);
  if (digitalRead(PIN_DHT) == LOW) return DHT_BUS_LOW;
  pinMode(PIN_DHT, OUTPUT);          // start signal: >= 1 ms low
  digitalWrite(PIN_DHT, LOW);
  delayMicroseconds(1100);
  uint8_t data[5] = {0, 0, 0, 0, 0};
  pinMode(PIN_DHT, INPUT_PULLUP);
  delayMicroseconds(10);
  uint8_t res = dhtReadBits(data, getCpuFrequencyMhz());
  if (res != DHT_OK) return res;
  if (data[4] != (uint8_t)(data[0] + data[1] + data[2] + data[3])) return DHT_CHECKSUM;
  h = (((uint16_t)data[0] << 8) | data[1]) * 0.1f;
  t = (((uint16_t)(data[2] & 0x7F) << 8) | data[3]) * 0.1f;
  if (data[2] & 0x80) t = -t;
  return DHT_OK;
}

// After ~30 s without a good reading the sensor is left alone for 20 s (line released, no
// start signals) before the next try.
uint32_t dhtRestUntil = 0, dhtRests = 0;

// So far only a power cut brought a hung DHT22 back. After 5 min without a good reading the
// ESP restarts once (at most every 6 h) to find out whether a plain reset is enough; the
// outcome is kept in RTC memory (survives the reset, not a power cut) and shown in /data.
enum DhtAutoRst : uint32_t { DAR_NONE, DAR_PENDING, DAR_HELPED, DAR_NO_HELP };
const char *const DAR_TEXT[] = {"-", "pending", "helped", "did not help"};
RTC_NOINIT_ATTR uint32_t darMagic, darEpoch, darState;
constexpr uint32_t DAR_MAGIC = 0x44415232;   // changed once to drop the state of a test run
constexpr uint32_t DAR_AFTER_S = 300, DAR_MIN_GAP_S = 6UL * 3600UL;
bool darThisBoot = false;            // this boot was such a restart
void persistAll();

void dhtAutoRestartCheck() {
  if (darState == DAR_PENDING && millis() > 20000) {        // first boot after the restart
    if (dhtFailStreak == 0 && dhtLastOkMs) darState = DAR_HELPED;
    else if (millis() - dhtLastOkMs > 90000) darState = DAR_NO_HELP;
  }
  if (dhtFailStreak < DAR_AFTER_S || darState == DAR_PENDING || !timeValid()) return;
  uint32_t now = (uint32_t)time(nullptr);
  if (darEpoch && now - darEpoch < DAR_MIN_GAP_S) return;
  Serial.println("DHT22 not responding for 5 min - restarting");
  darEpoch = now;
  darState = DAR_PENDING;
  persistAll();
  delay(200);
  ESP.restart();
}

void sampleSensors() {
  bool resting = (int32_t)(millis() - dhtRestUntil) < 0;
  if (!resting && (!dhtReadOnce || millis() - dhtReadMs >= 2000)) {   // DHT22: at most one read per 2 s
    dhtReadOnce = true;
    dhtReadMs = millis();
    uint8_t r = dhtRead(dhtT, dhtH);
    dhtResultCount[r]++;
    if (r != DHT_OK) { dhtLastFail = r; dhtLastFailMs = millis(); }
  }
  float t = dhtT, h = dhtH;
  bool plausible = !isnan(t) && !isnan(h) && t > -20 && t < 70 && h > 0 && h <= 100;   // 0/0 is a typical DHT glitch
  if (plausible) {
    bool tOk = tempFilter.accept(t, 3.0f);   // °C per second
    bool hOk = humFilter.accept(h, 10.0f);   // % RH per second
    if (tOk && hOk) {
      tempRing.push(t);
      humRing.push(h);
      dhtLastOkMs = millis();
      dhtFailStreak = 0;
    }
  } else {
    dhtErrors++;
    if (++dhtFailStreak % 30 == 0) {   // 30 s without a good reading: let the sensor rest
      pinMode(PIN_DHT, INPUT_PULLUP);
      dhtRestUntil = millis() + 20000;
      dhtRests++;
    }
  }
  if (millis() - dhtLastOkMs > DHT_HOLD_MS) {      // sensor gone: stop showing stale values
    tempRing = Ring(); humRing = Ring();
    tempFilter = SpikeFilter(); humFilter = SpikeFilter();
  }
  dhtAutoRestartCheck();

  int raw = readSoilRaw();
  if (rawFilter.accept(raw, 300)) {   // mV per second
    rawRing.push(raw);
    soilEma = isnan(soilEma) ? raw : soilEma + SOIL_EMA_ALPHA * (raw - soilEma);
  }
  if (samples < AVG_N) samples++;

  avgTemp = tempRing.avg();
  avgHum = humRing.avg();
  avgRaw = soilEma;
  soilPct = rawToPctSteady(avgRaw, soilPct);

  // only track min/max once the 10 s window is full
  if (samples >= AVG_N) {
    if (mmSince == 0 && timeValid()) mmSince = time(nullptr);
    mmTemp.add(avgTemp);
    mmHum.add(avgHum);
    if (soilPct >= 0) mmSoil.add(soilPct);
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

// 24 h history survives restarts / power cuts: saved to the flash file system every 15 min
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
  if (!fsOk) return;
  const char *path = LittleFS.exists("/hist.bin") ? "/hist.bin" : "/hist.tmp";
  File f = LittleFS.open(path, "r");
  if (!f) return;
  uint32_t hdr[3];
  if (f.size() == sizeof(hdr) + sizeof(hist) && f.read((uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr) &&
      hdr[0] == HIST_MAGIC && hdr[1] < (uint32_t)HIST_N && hdr[2] <= (uint32_t)HIST_N &&
      f.read((uint8_t *)hist, sizeof(hist)) == sizeof(hist)) {
    histHead = hdr[1];
    histCount = hdr[2];
    Serial.printf("History restored: %d points\n", histCount);
  } else {
    histHead = histCount = 0;
  }
  f.close();
}

// everything that should survive a restart but isn't saved on every change
void persistAll() {
  saveMinMax();
  saveHistory();
}

void checkWatering() {
  if (soilPct < 0) return;
  waterWindow[waterWindowIdx] = soilPct;
  waterWindowIdx = (waterWindowIdx + 1) % 6;
  if (waterWindowCount < 6) waterWindowCount++;
  int lowest = 101;
  for (int i = 0; i < waterWindowCount; i++) lowest = min(lowest, waterWindow[i]);
  bool recentlyLogged = timeValid() && lastWatered && time(nullptr) - lastWatered < 1800;
  if (soilPct - lowest >= 15 && !recentlyLogged) {
    markWatered(true);
    waterWindowCount = 0;
  }
}

void checkAlerts() {
  if (samples < AVG_N) return;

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

// ----------------------------------------------------------------------------
//  OLED
// ----------------------------------------------------------------------------
void centerText(const String &s, int y, int size) {
  int16_t x1, y1; uint16_t w, h;
  oled.setTextSize(size);
  oled.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  oled.setCursor((128 - w) / 2, y);
  oled.print(s);
}

void header(const char *title) {
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print(title);
  oled.setCursor(104, 0);
  oled.print(WiFi.status() == WL_CONNECTED ? "WiFi" : (apActive ? " AP " : " -- "));
  oled.drawFastHLine(0, 10, 128, SSD1306_WHITE);
}

void footerMinMax(float lo, float hi, int dec, const char *unit) {
  oled.setTextSize(1);
  String s = "min " + fmt(lo, dec, unit) + "  max " + fmt(hi, dec, unit);
  centerText(s, 56, 1);
}

// One serrated leaflet, angle 0 = straight up
void drawLeaflet(int bx, int by, float angDeg, float len) {
  float a = angDeg * DEG_TO_RAD;
  float dx = sinf(a), dy = -cosf(a);
  float px = -dy, py = dx;
  float w = len * 0.17f;
  auto halfW = [&](float f) { return f <= 0.45f ? w * f / 0.45f : w * (1 - f) / 0.55f; };
  auto ex = [&](float f, int s) { return bx + dx * len * f + px * s * halfW(f); };
  auto ey = [&](float f, int s) { return by + dy * len * f + py * s * halfW(f); };

  int tx = bx + dx * len, ty = by + dy * len;
  oled.fillTriangle(bx, by, ex(0.45f, 1), ey(0.45f, 1), tx, ty, SSD1306_WHITE);
  oled.fillTriangle(bx, by, ex(0.45f, -1), ey(0.45f, -1), tx, ty, SSD1306_WHITE);
  if (len < 12) return;
  for (int s = -1; s <= 1; s += 2) {
    for (float f = 0.3f; f < 0.85f; f += 0.13f) {
      float x2 = ex(f + 0.07f, s), y2 = ey(f + 0.07f, s);
      oled.fillTriangle(ex(f, s), ey(f, s), x2, y2,
                        x2 + px * s * 2.0f + dx * 1.5f, y2 + py * s * 2.0f + dy * 1.5f, SSD1306_WHITE);
    }
  }
}

void drawLeafPage() {
  const int bx = 64, by = 44;
  const float leaflets[][2] = {{0, 30}, {-35, 26}, {35, 26}, {-70, 20}, {70, 20}, {-108, 11}, {108, 11}};
  for (auto &l : leaflets) drawLeaflet(bx, by, l[0], l[1]);
  oled.fillRect(bx - 1, by, 2, 10, SSD1306_WHITE);
  centerText("~ stay green ~", 56, 1);
}

void renderPage(int page, bool blink) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  switch (page) {
    case 0: {
      header("SOIL MOISTURE");
      centerText(soilPct < 0 ? String("--") : String(soilPct) + "%", 16, 3);
      if (soilPct >= 0) {
        oled.drawRect(4, 42, 120, 9, SSD1306_WHITE);
        oled.fillRect(6, 44, 116 * soilPct / 100, 5, SSD1306_WHITE);
        int tx = 4 + 120 * alertThreshold / 100;
        oled.drawFastVLine(tx, 40, 13, SSD1306_WHITE);
      }
      if (soilPct >= 0 && soilPct < alertThreshold) {
        if (blink) centerText("!! WATER ME !!", 56, 1);
      } else {
        footerMinMax(mmSoil.lo, mmSoil.hi, 0, "%");
      }
      break;
    }
    case 1: {
      header("TEMPERATURE");
      oled.setTextSize(3);
      String v = fmt(avgTemp, 1);
      int16_t x1, y1; uint16_t w, h;
      oled.getTextBounds(v + "oC", 0, 0, &x1, &y1, &w, &h);
      oled.setCursor((128 - w) / 2, 20);
      oled.print(v);
      oled.setTextSize(1);
      oled.write(248);          // degree sign (cp437)
      oled.setTextSize(3);
      oled.print("C");
      footerMinMax(mmTemp.lo, mmTemp.hi, 1, "");
      break;
    }
    case 2:
      header("AIR HUMIDITY");
      centerText(fmt(avgHum, 1, "%"), 20, 3);
      footerMinMax(mmHum.lo, mmHum.hi, 0, "%");
      break;
    case 3: {
      float vpd = calcVpd(avgTemp, avgHum);
      header("VPD (LEAF)");
      centerText(fmt(vpd, 2, ""), 16, 3);
      centerText("kPa", 40, 1);
      centerText(vpdStage(vpd), 54, 1);
      break;
    }
    default:
      drawLeafPage();
      break;
  }
}

void drawPage(int page, bool blink) {
  renderPage(page, blink);
  oled.display();
}

// page sequence: soil, temp, hum, vpd, soil, temp, hum, vpd, leaf ...
const int PAGE_SEQ[] = {0, 1, 2, 3, 0, 1, 2, 3, 4};
constexpr int PAGE_SEQ_N = sizeof(PAGE_SEQ) / sizeof(PAGE_SEQ[0]);
int pageSeqIdx = 0;

// ----------------------------------------------------------------------------
//  OLED page transitions (non-blocking, one frame per loop pass)
//  old and new page are rendered into two frame buffers and blended per pixel
// ----------------------------------------------------------------------------
enum Transition { TR_SLIDE, TR_PUSH_UP, TR_DISSOLVE };
constexpr int TR_FRAMES = 12;
constexpr uint32_t TR_FRAME_MS = 15;
uint8_t fbFrom[128 * 64 / 8], fbTo[128 * 64 / 8];
Transition trType = TR_SLIDE;
int trStep = -1;                 // -1 = no transition running
uint32_t trLastMs = 0;

// pixel of a saved frame buffer in logical (rotated 180°) coordinates
inline bool fbPixel(const uint8_t *b, int x, int y) {
  x = 127 - x; y = 63 - y;
  return (b[x + (y >> 3) * 128] >> (y & 7)) & 1;
}

inline uint8_t dissolveRank(int x, int y) {   // fixed pseudo-random order of the pixels
  uint32_t h = (uint32_t)(x * 73 + y * 151) ^ (uint32_t)(x * y * 31);
  return (h * 2654435761UL) >> 24;
}

void startTransition(int fromPage, int toPage, bool blink) {
  memcpy(fbFrom, oled.getBuffer(), sizeof(fbFrom));   // what is on screen right now
  renderPage(toPage, blink);
  memcpy(fbTo, oled.getBuffer(), sizeof(fbTo));
  if (fromPage == 4 || toPage == 4) trType = TR_DISSOLVE;   // leaf page fades in / out
  else if (toPage == 0) trType = TR_PUSH_UP;                // new round starts from below
  else trType = TR_SLIDE;
  trStep = 0;
  trLastMs = 0;
}

void stepTransition() {
  trStep++;
  float p = (float)trStep / TR_FRAMES;
  float e = 1 - (1 - p) * (1 - p) * (1 - p);   // ease-out cubic
  oled.clearDisplay();
  if (trType == TR_SLIDE) {
    int k = lroundf(e * 128);
    for (int y = 0; y < 64; y++)
      for (int x = 0; x < 128; x++) {
        int sx = x + k;
        if (sx < 128 ? fbPixel(fbFrom, sx, y) : fbPixel(fbTo, sx - 128, y)) oled.drawPixel(x, y, SSD1306_WHITE);
      }
  } else if (trType == TR_PUSH_UP) {
    int k = lroundf(e * 64);
    for (int y = 0; y < 64; y++)
      for (int x = 0; x < 128; x++) {
        int sy = y + k;
        if (sy < 64 ? fbPixel(fbFrom, x, sy) : fbPixel(fbTo, x, sy - 64)) oled.drawPixel(x, y, SSD1306_WHITE);
      }
  } else {
    int limit = lroundf(p * 256);
    for (int y = 0; y < 64; y++)
      for (int x = 0; x < 128; x++)
        if (dissolveRank(x, y) < limit ? fbPixel(fbTo, x, y) : fbPixel(fbFrom, x, y)) oled.drawPixel(x, y, SSD1306_WHITE);
  }
  if (trStep >= TR_FRAMES) {
    memcpy(oled.getBuffer(), fbTo, sizeof(fbTo));   // land exactly on the new page
    trStep = -1;
  }
  oled.display();
}

void bootScreen(const String &line) {
  if (!oledOk) return;
  oled.clearDisplay();
  drawLeafPage();
  oled.fillRect(0, 54, 128, 10, SSD1306_BLACK);
  centerText(line, 56, 1);
  oled.display();
}

// ----------------------------------------------------------------------------
//  Web server
// ----------------------------------------------------------------------------
void putNum(JsonObject o, const char *k, float v, int dec) {
  if (isnan(v)) o[k] = nullptr;
  else o[k] = serialized(String(v, dec));
}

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
  d["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
  d["ip"] = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
  d["telegram"] = tgEnabled();
  d["dhtOk"] = !isnan(avgTemp);
  d["dhtErrors"] = dhtErrors;
  JsonObject dd = d["dht"].to<JsonObject>();   // DHT22 diagnostics: reads per result, last failure
  for (int i = 0; i < DHT_RESULTS; i++) dd[DHT_RESULT_TEXT[i]] = dhtResultCount[i];
  dd["lastFail"] = dhtLastFail == DHT_OK ? "-" : DHT_RESULT_TEXT[dhtLastFail];
  dd["lastFailAgo"] = dhtLastFailMs ? (millis() - dhtLastFailMs) / 1000 : 0;
  dd["okAgo"] = (millis() - dhtLastOkMs) / 1000;
  dd["streak"] = dhtFailStreak;
  dd["rests"] = dhtRests;
  dd["autoRestart"] = DAR_TEXT[darState <= DAR_NO_HELP ? darState : 0];
  dd["autoRestartAt"] = darEpoch;
  d["warmingUp"] = samples < AVG_N;
  d["resetReason"] = resetReasonText();
  d["lastStage"] = lastStage;
  d["lastUptime"] = lastUptime;
  size_t cdAddr = 0, cdSize = 0;
  d["coredump"] = esp_core_dump_image_get(&cdAddr, &cdSize) == ESP_OK ? cdSize : 0;

  JsonObject c = d["cam"].to<JsonObject>();
  c["online"] = camOnline();
  if (cam.known) c["ip"] = cam.ip.toString();
  if (cam.seenMs) {
    c["rssi"] = cam.rssi;
    c["shot"] = cam.shot;
    c["bytes"] = cam.bytes;
    c["w"] = cam.w;
    c["h"] = cam.h;
    c["refresh"] = cam.refresh;
    c["photoHour"] = cam.photoHour;
    c["lastTg"] = cam.lastTg;
    c["sd"] = cam.sd;
    c["sensorOk"] = cam.sensorOk;
    c["uptime"] = cam.uptime;
  }

  String out;
  serializeJson(doc, out);
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", out);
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

void handleHistory() {
  stage(60);
  // built in RAM (~8 KB) and sent in one go with a time limit, see sendBounded()
  String out;
  out.reserve(histCount * 28 + 8);
  out = "[";
  int start = (histHead - histCount + HIST_N) % HIST_N;
  // points recorded before NTP sync have t = 0; once the history has real timestamps they
  // would break the chart's time axis, so leave them out
  bool newestTimed = histCount && hist[(histHead - 1 + HIST_N) % HIST_N].t > 0;
  bool first = true;
  for (int i = 0; i < histCount; i++) {
    const HistPoint &p = hist[(start + i) % HIST_N];
    if (newestTimed && p.t == 0) continue;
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
  stage(61);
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
  server.send(ok ? 200 : 400, "application/json",
              String("{\"ok\":") + (ok ? "true" : "false") + ",\"msg\":\"" + msg + "\"}");
}

void handleCalibrate() {
  String type = server.arg("type");
  // calibrate on the 10 s mean (the EMA may still be catching up right after watering)
  float ring = rawRing.avg();
  if (samples < AVG_N || isnan(ring)) return sendResult(false, "Sensor still warming up, try again in a few seconds.");
  int raw = lroundf(ring);
  soilEma = avgRaw = ring;
  if (type == "wet") {
    if (abs(raw - dryRaw) < 150) return sendResult(false, "Reading is too close to the dry value - is the sensor in wet soil?");
    wetRaw = raw;
    saveSettings();
    soilPct = rawToPct(avgRaw);
    markWatered(false);
    sendResult(true, "Calibrated: 100% = " + String(raw) + " mV");
  } else if (type == "dry") {
    if (abs(raw - wetRaw) < 150) return sendResult(false, "Reading is too close to the wet value - is the sensor dry?");
    dryRaw = raw;
    saveSettings();
    soilPct = rawToPct(avgRaw);
    sendResult(true, "Calibrated: 0% = " + String(raw) + " mV");
  } else {
    sendResult(false, "Unknown calibration type");
  }
}

void handleResetMinMax() {
  mmTemp.reset(); mmHum.reset(); mmSoil.reset();
  mmSince = timeValid() ? time(nullptr) : 0;
  saveMinMax();
  sendResult(true, "Min/Max reset");
}

void handleSettings() {
  if (server.hasArg("threshold")) alertThreshold = constrain(server.arg("threshold").toInt(), 5, 95);
  if (server.hasArg("reportHour")) reportHour = constrain(server.arg("reportHour").toInt(), -1, 23);
  saveSettings();
  sendResult(true, "Settings saved");
}

void handleWatered() {
  markWatered(false);
  sendResult(true, "Watering logged");
}

void handleTelegramTest() {
  if (!tgEnabled()) return sendResult(false, "Telegram is not configured (see config.h)");
  bool ok = tgSendChecked(statusReport("Test from the dashboard"));
  sendResult(ok, ok ? "Message sent" : "Sending failed");
}

void setupWeb() {
  server.on("/", HTTP_GET, [] {   // 17 KB: same time limit as /history, see sendBounded()
    server.setContentLength(sizeof(INDEX_HTML) - 1);
    server.send(200, "text/html", "");
    sendBounded(INDEX_HTML, sizeof(INDEX_HTML) - 1, 15000);
  });
  server.on("/data", HTTP_GET, handleData);
  server.on("/history", HTTP_GET, handleHistory);
  server.on("/coredump", HTTP_GET, handleCoreDump);
  server.on("/api/calibrate", HTTP_POST, handleCalibrate);
  server.on("/api/reset-minmax", HTTP_POST, handleResetMinMax);
  server.on("/api/settings", HTTP_POST, handleSettings);
  server.on("/api/watered", HTTP_POST, handleWatered);
  server.on("/api/telegram-test", HTTP_POST, handleTelegramTest);
  server.onNotFound([] { server.send(404, "text/plain", "404 - nothing growing here"); });
  server.begin();
}

// ----------------------------------------------------------------------------
//  WiFi
// ----------------------------------------------------------------------------
// Why did the chip (re)boot? Shown in the Telegram boot message and in /data.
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

void setupWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  bootScreen("Connecting WiFi...");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("WiFi connected: http://%s\n", WiFi.localIP().toString().c_str());
    bootScreen(WiFi.localIP().toString());
  } else {
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    apActive = true;
    Serial.printf("WiFi failed - AP '%s' at http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
    bootScreen("AP " + WiFi.softAPIP().toString());
  }
  delay(2500);
}

void maintainWifi() {
  // setAutoReconnect() alone is unreliable (never retries if the first connect failed, or after
  // some disconnect reasons) -> actively retry, and reboot if the link stays down for too long.
  static uint32_t lostSince = 0, lastTry = 0;
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (lostSince) Serial.printf("WiFi back after %lus\n", (unsigned long)((now - lostSince) / 1000));
    lostSince = 0;
  } else {
    if (!lostSince) { lostSince = now; lastTry = now; Serial.println("WiFi lost"); }
    if (now - lastTry >= 20000) {          // retry every 20 s
      lastTry = now;
      Serial.println("WiFi reconnect attempt");
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
    if (now - lostSince >= 10UL * 60UL * 1000UL) {   // 10 min without WiFi -> full restart
      Serial.println("WiFi down for 10 min - restarting");
      persistAll();
      delay(200);
      ESP.restart();
    }
  }
  if (apActive && WiFi.status() == WL_CONNECTED) {
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apActive = false;
  }
  if (!bootMsgSent && WiFi.status() == WL_CONNECTED && tgEnabled()) {
    bootMsgSent = tgSend("🌱 <b>Green Guardian is online</b>\nDashboard: http://" + WiFi.localIP().toString() +
                         "\nReset reason: " + String(resetReasonText()) +
                         (darThisBoot ? " (DHT22 not responding for 5 min)" : "") + "\nSend /help for commands.");
  }
}

// ----------------------------------------------------------------------------
//  Setup / loop
// ----------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Green Guardian ===");
  Serial.printf("Reset reason: %s\n", resetReasonText());
  if (bcMagic == BC_MAGIC && esp_reset_reason() != ESP_RST_POWERON) {
    lastStage = bcStage;
    lastUptime = bcUptime;
    Serial.printf("Before reset: stage %u, uptime %u s\n", lastStage, lastUptime);
  }
  bcMagic = BC_MAGIC;
  stage(1);
  if (darMagic != DAR_MAGIC || esp_reset_reason() == ESP_RST_POWERON || darState > DAR_NO_HELP) {
    darMagic = DAR_MAGIC; darEpoch = 0; darState = DAR_NONE;   // power cut: start over
  }
  darThisBoot = darState == DAR_PENDING;

  analogReadResolution(12);
  analogSetPinAttenuation(PIN_SOIL, ADC_11db);
  dht.begin();

  Wire.begin(I2C_SDA, I2C_SCL);
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOk) {
    oled.setRotation(2);      // display mounted upside down -> rotate 180°
    oled.cp437(true);
    oled.setTextColor(SSD1306_WHITE);
  } else {
    Serial.println("OLED not found - check wiring / address");
  }
  bootScreen("Green Guardian");
  delay(1500);

  loadSettings();
  fsOk = LittleFS.begin(true);   // formats the partition on first use
  if (!fsOk) Serial.println("LittleFS mount failed - history won't survive restarts");
  loadHistory();
  setupWifi();

  configTzTime(TZ_INFO, NTP_SERVER);
  tgClient.setInsecure();
  // defaults are 30 s connect + 120 s TLS handshake -> would trip the watchdog on a dead link
  tgClient.setTimeout(8);             // seconds (Core 2.x)
  tgClient.setHandshakeTimeout(12);   // seconds

  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {
    esp_task_wdt_delete(NULL);   // the upload blocks loop() for a while
    persistAll();
    bootScreen("OTA update...");
  });
  ArduinoOTA.onError([](ota_error_t) { esp_task_wdt_add(NULL); });   // aborted update: watchdog back on
  ArduinoOTA.begin();
  MDNS.addService("http", "tcp", 80);

  setupWeb();
  camUdp.begin(CAM_LINK_PORT);

  esp_task_wdt_init(WDT_TIMEOUT_S, true);   // reboot if loop() hangs
  esp_task_wdt_add(NULL);
}

// Heap fragmentation guard: restart if memory gets critically low (settings live in NVS, so nothing is lost)
void checkHeap() {
  if (ESP.getFreeHeap() < HEAP_MIN_FREE || ESP.getMaxAllocHeap() < HEAP_MIN_BLOCK) {
    Serial.printf("Low heap (free %u, block %u) - restarting\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    persistAll();
    delay(200);
    ESP.restart();
  }
}

void loop() {
  static uint32_t tSample = 0, tPage = 0, tRedraw = 0, tHist = 0, tWater = 0,
                  tAlert = 0, tTg = 0, tPersist = 0, tDaily = 0, tHeap = 0, tCam = 0;
  static bool histSeeded = false;
  uint32_t now = millis();

  feedWdt();
  stage(10);
  server.handleClient();
  stage(11);
  ArduinoOTA.handle();

  stage(12);
  if (now - tSample >= 1000) { tSample = now; sampleSensors(); }
  stage(13);
  if (now - tCam >= 250) { tCam = now; pollCamLink(); }

  stage(14);
  if (oledOk) {
    if (now - tPage >= 3000) {
      tPage = now;
      int from = PAGE_SEQ[pageSeqIdx];
      pageSeqIdx = (pageSeqIdx + 1) % PAGE_SEQ_N;
      startTransition(from, PAGE_SEQ[pageSeqIdx], (now / 500) % 2);
    }
    if (trStep >= 0) {
      if (now - trLastMs >= TR_FRAME_MS) { trLastMs = now; stepTransition(); tRedraw = now; }
    } else if (now - tRedraw >= 500) {
      tRedraw = now;
      drawPage(PAGE_SEQ[pageSeqIdx], (now / 500) % 2);
    }
  }

  stage(15);
  if (samples >= AVG_N && (!histSeeded || now - tHist >= HIST_INTERVAL_MS)) {
    tHist = now; histSeeded = true; recordHistory();
  }
  stage(16);
  if (now - tWater >= 30000) { tWater = now; checkWatering(); }
  if (now - tAlert >= 10000) {
    tAlert = now;
    stage(17); maintainWifi();
    stage(18); checkAlerts();
  }
  stage(19);
  if (now - tDaily >= 30000) { tDaily = now; checkDailyReport(); }
  stage(20);
  if (now - tTg >= 8000) { tTg = now; pollTelegram(); }
  stage(21);
  if (now - tHeap >= 60000) { tHeap = now; checkHeap(); }
  stage(22);
  if (now - tPersist >= 15UL * 60UL * 1000UL) { tPersist = now; persistAll(); }
  stage(0);
}
