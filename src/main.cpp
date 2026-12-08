// =============================================================================
//  Green Guardian – sensor ESP32 (measuring head + OLED)
//  DHT22 (temp/humidity) + capacitive soil moisture sensor + 0.96" SSD1306 OLED.
//  Sends its readings every 2 s via ESP-NOW to the tent camera (cam/), which runs
//  WiFi, the web dashboard, the 24 h history, alerts and the Telegram bot.
//
//  This ESP32 only joins WiFi for updates: on request from the dashboard
//  ("sensor update mode", OTA as greenguardian-sensor.local) or by itself when the
//  camera has not answered for 5 minutes.
// =============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_adc_cal.h>
#include <esp_attr.h>
#include <esp_core_dump.h>
#include <hal/cpu_hal.h>
#include <soc/gpio_struct.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <sys/time.h>
#include <time.h>
#include <algorithm>

#include "config.h"
#include "gg_now.h"
#include "gg_restart.h"
#include "gg_ota.h"
#include "gg_build.h"

#ifndef SENSOR_HOSTNAME
#define SENSOR_HOSTNAME "greenguardian-sensor"   // OTA address while in WiFi
#endif

// ----------------------------------------------------------------------------
//  Hardware / services
// ----------------------------------------------------------------------------
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
Preferences prefs;
bool oledOk = false;

// ----------------------------------------------------------------------------
//  Crash diagnostics: which part of loop() was running when the chip reset. Kept in RTC
//  memory, which survives a watchdog / crash reset (not a power cut). Sent to the camera.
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
//  Settings (persisted). The sensor owns everything the OLED needs: soil calibration,
//  water threshold and min/max. The camera changes them with ESP-NOW commands.
// ----------------------------------------------------------------------------
// Soil calibration: analog sensor in millivolts (analogReadMilliVolts, eFuse-corrected),
// STEMMA soil sensor in its own counts; dryRaw/wetRaw is the set of the sensor in use.
// Older firmware stored raw ADC counts under "dry"/"wet"; those keys are left untouched and
// converted once to mV ("dryMv"/"wetMv") with the same characterisation analogReadMilliVolts uses.
int dryMv = DEFAULT_DRY_RAW, wetMv = DEFAULT_WET_RAW;   // analog sensor
int dryCap = 350, wetCap = 1000;                        // STEMMA soil sensor (rough defaults)
int dryRaw = DEFAULT_DRY_RAW;   // in use
int wetRaw = DEFAULT_WET_RAW;
extern bool stemmaOk;
int alertThreshold = DEFAULT_ALERT_THRESHOLD;
// settings of the old all-in-one firmware, handed to the camera once (it owns them now)
int8_t legacyReportHour = -2;
uint32_t legacyWatered = 0;
int32_t legacyReportKey = 0;

int countsToMv(int counts);

void loadSettings() {
  prefs.begin("guardian", true);
  dryMv = prefs.isKey("dryMv") ? prefs.getInt("dryMv") : countsToMv(prefs.getInt("dry", DEFAULT_DRY_RAW));
  wetMv = prefs.isKey("wetMv") ? prefs.getInt("wetMv") : countsToMv(prefs.getInt("wet", DEFAULT_WET_RAW));
  dryCap = prefs.getInt("dryCap", dryCap);
  wetCap = prefs.getInt("wetCap", wetCap);
  dryRaw = dryMv;
  wetRaw = wetMv;
  alertThreshold = prefs.getInt("thresh", DEFAULT_ALERT_THRESHOLD);
  if (prefs.isKey("repHour")) legacyReportHour = prefs.getInt("repHour");
  legacyWatered = prefs.getULong("watered", 0);
  legacyReportKey = prefs.getInt("repKey", 0);
  mmTemp.lo = prefs.getFloat("tLo", NAN); mmTemp.hi = prefs.getFloat("tHi", NAN);
  mmHum.lo  = prefs.getFloat("hLo", NAN); mmHum.hi  = prefs.getFloat("hHi", NAN);
  mmSoil.lo = prefs.getFloat("sLo", NAN); mmSoil.hi = prefs.getFloat("sHi", NAN);
  mmSince = prefs.getULong("mmSince", 0);
  prefs.end();
}

void saveSettings() {
  if (stemmaOk) { dryCap = dryRaw; wetCap = wetRaw; }
  else { dryMv = dryRaw; wetMv = wetRaw; }
  prefs.begin("guardian", false);
  prefs.putInt("dryMv", dryMv);
  prefs.putInt("wetMv", wetMv);
  prefs.putInt("dryCap", dryCap);
  prefs.putInt("wetCap", wetCap);
  prefs.putInt("thresh", alertThreshold);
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

// everything that should survive a restart but isn't saved on every change
void persistAll() { saveMinMax(); }

// Loop watchdog: reboots if loop() hangs.
constexpr uint32_t WDT_TIMEOUT_S = 90;
void feedWdt() { esp_task_wdt_reset(); }

// ----------------------------------------------------------------------------
//  Helpers
// ----------------------------------------------------------------------------
bool timeValid() { return time(nullptr) > 1700000000; }

String fmt(float v, int dec, const char *unit = "") {
  if (isnan(v)) return "--";
  return String(v, dec) + unit;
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

// short names: the OLED has 21 characters per line (the dashboard uses the long ones)
const char *vpdStage(float v) {
  if (isnan(v)) return "--";
  if (v < 0.4f) return "too low: mold risk";
  if (v < 0.8f) return "seedlings / clones";
  if (v < 1.2f) return "veg. sweet spot";
  if (v < 1.6f) return "flower sweet spot";
  return "too high: stress";
}

// ----------------------------------------------------------------------------
//  Optional I2C sensors on the OLED's bus, found automatically, also when plugged in later:
//  Adafruit SHT45 (0x44) replaces the DHT22, Adafruit STEMMA soil sensor (seesaw, 0x36)
//  replaces the analog soil sensor. If one stops answering, the old sensor takes over again.
// ----------------------------------------------------------------------------
constexpr uint8_t SHT4X_ADDR = 0x44, SEESAW_ADDR = 0x36;
bool shtOk = false, stemmaOk = false;          // in use
uint8_t shtFails = 0, stemmaFails = 0;
uint16_t i2cRecoveries = 0;

bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// A sensor that hangs mid-transfer can hold SDA low and block the whole bus (OLED included):
// clock it free and send a STOP, then start the bus again.
void i2cRecover() {
  Wire.end();
  pinMode(I2C_SDA, INPUT_PULLUP);
  pinMode(I2C_SCL, OUTPUT_OPEN_DRAIN);
  digitalWrite(I2C_SCL, HIGH);
  for (int i = 0; i < 9 && digitalRead(I2C_SDA) == LOW; i++) {
    digitalWrite(I2C_SCL, LOW);
    delayMicroseconds(5);
    digitalWrite(I2C_SCL, HIGH);
    delayMicroseconds(5);
  }
  pinMode(I2C_SDA, OUTPUT_OPEN_DRAIN);
  digitalWrite(I2C_SDA, LOW);
  delayMicroseconds(5);
  digitalWrite(I2C_SDA, HIGH);
  delayMicroseconds(5);
  Wire.begin(I2C_SDA, I2C_SCL);
  i2cRecoveries++;
}

uint8_t shtCrc(const uint8_t *d) {           // CRC-8, polynomial 0x31, init 0xFF (Sensirion)
  uint8_t c = 0xFF;
  for (int i = 0; i < 2; i++) {
    c ^= d[i];
    for (int b = 0; b < 8; b++) c = c & 0x80 ? (c << 1) ^ 0x31 : c << 1;
  }
  return c;
}

// SHT45, high precision (~9 ms). false = no answer or a CRC error.
bool shtRead(float &t, float &h) {
  Wire.beginTransmission(SHT4X_ADDR);
  Wire.write(0xFD);
  if (Wire.endTransmission() != 0) return false;
  delay(10);
  if (Wire.requestFrom(SHT4X_ADDR, (uint8_t)6) != 6) return false;
  uint8_t b[6];
  for (auto &x : b) x = Wire.read();
  if (shtCrc(b) != b[2] || shtCrc(b + 3) != b[5]) return false;
  t = -45 + 175.0f * (uint16_t)((b[0] << 8) | b[1]) / 65535.0f;
  h = constrain(-6 + 125.0f * (uint16_t)((b[3] << 8) | b[4]) / 65535.0f, 0.0f, 100.0f);
  return true;
}

// seesaw register read: the chip needs a few ms between request and answer
bool seesawRead(uint8_t base, uint8_t fn, uint8_t *buf, uint8_t n, uint16_t waitUs) {
  Wire.beginTransmission(SEESAW_ADDR);
  Wire.write(base);
  Wire.write(fn);
  if (Wire.endTransmission() != 0) return false;
  delayMicroseconds(waitUs);
  if (Wire.requestFrom(SEESAW_ADDR, n) != n) return false;
  for (int i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

bool stemmaProbe() {
  uint8_t id = 0;
  return seesawRead(0x00, 0x01, &id, 1, 1000) && id == 0x55;   // status base, hardware id (SAMD09/10)
}

// capacitive moisture: touch channel 0, ~300 in dry air .. ~1000+ in wet soil
bool stemmaMoisture(int &v) {
  uint8_t b[2];
  for (int i = 0; i < 3; i++) {
    if (seesawRead(0x0F, 0x10, b, 2, 5000)) {
      uint16_t x = (b[0] << 8) | b[1];
      if (x != 0xFFFF) { v = x; return true; }
    }
    delay(1);
  }
  return false;
}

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
float soilEma = NAN;              // smoothed reading as measured

// Temperature compensation of the capacitive (analog) sensor: it reads "wetter" when it gets
// colder - every night after lights-off the soil seemed to take up water (+3 % without watering).
// The soil follows the air with a lag, so the air temperature is smoothed with a 1 h time
// constant (soilTemp), and every reading is referred to SOIL_TREF_C. Coefficient from a fit over
// the night of 7/8 Dec 2026 (6-8 mV per °C, depending on the assumed lag).
constexpr float SOIL_TC_MV_PER_C = 6.5f;
constexpr float SOIL_TREF_C = 24.0f;
constexpr float SOIL_T_TAU_S = 3600.0f;
float soilTemp = NAN;
float soilComp() { return stemmaOk || isnan(soilTemp) ? 0 : SOIL_TC_MV_PER_C * (soilTemp - SOIL_TREF_C); }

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

// switches the soil source; the sensors have different units, so the filters start over
void selectSoil(bool stemma) {
  stemmaOk = stemma;
  stemmaFails = 0;
  dryRaw = stemma ? dryCap : dryMv;
  wetRaw = stemma ? wetCap : wetMv;
  rawFilter = SpikeFilter();
  rawRing = Ring();
  soilEma = NAN;
}

void useSht(bool on) {
  shtOk = on;
  shtFails = 0;
  tempFilter = SpikeFilter(); humFilter = SpikeFilter();
  tempRing = Ring(); humRing = Ring();
}

// every 30 s (and at start): a newly plugged-in I2C sensor takes over
void i2cProbe() {
  if (!shtOk && i2cPresent(SHT4X_ADDR)) useSht(true);
  if (!stemmaOk && stemmaProbe()) selectSoil(true);
}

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
  ggRestart("DHT22 silent 5 min");
}

void sampleSensors() {
  float t = NAN, h = NAN;
  if (shtOk && !shtRead(t, h) && ++shtFails >= 5) {     // SHT45 gone: the DHT22 takes over
    useSht(false);
    i2cRecover();
  }
  if (!shtOk) {
    bool resting = (int32_t)(millis() - dhtRestUntil) < 0;
    if (!resting && (!dhtReadOnce || millis() - dhtReadMs >= 2000)) {   // DHT22: at most one read per 2 s
      dhtReadOnce = true;
      dhtReadMs = millis();
      uint8_t r = dhtRead(dhtT, dhtH);
      dhtResultCount[r]++;
      if (r != DHT_OK) { dhtLastFail = r; dhtLastFailMs = millis(); }
    }
    t = dhtT;
    h = dhtH;
  } else if (!isnan(t)) {
    shtFails = 0;
  }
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
    if (++dhtFailStreak % 30 == 0 && !shtOk) {   // 30 s without a good reading: let the DHT22 rest
      pinMode(PIN_DHT, INPUT_PULLUP);
      dhtRestUntil = millis() + 20000;
      dhtRests++;
    }
  }
  if (millis() - dhtLastOkMs > DHT_HOLD_MS) {      // sensor gone: stop showing stale values
    tempRing = Ring(); humRing = Ring();
    tempFilter = SpikeFilter(); humFilter = SpikeFilter();
  }
  if (!shtOk) dhtAutoRestartCheck();   // a restart only ever helped the DHT22

  int raw = 0;
  bool soilOk = true;
  if (stemmaOk && !stemmaMoisture(raw)) {
    soilOk = false;
    if (++stemmaFails >= 5) { selectSoil(false); i2cRecover(); }   // the analog sensor takes over
  } else if (stemmaOk) {
    stemmaFails = 0;
  }
  if (!stemmaOk && soilOk) raw = readSoilRaw();
  if (soilOk && rawFilter.accept(raw, 300)) {   // mV (analog) or counts (STEMMA) per second
    rawRing.push(raw);
    soilEma = isnan(soilEma) ? raw : soilEma + SOIL_EMA_ALPHA * (raw - soilEma);
  }
  if (samples < AVG_N) samples++;

  avgTemp = tempRing.avg();
  avgHum = humRing.avg();
  if (!isnan(avgTemp)) soilTemp = isnan(soilTemp) ? avgTemp : soilTemp + (avgTemp - soilTemp) / SOIL_T_TAU_S;
  avgRaw = soilEma - soilComp();      // referred to SOIL_TREF_C
  soilPct = rawToPctSteady(avgRaw, soilPct);

  // only track min/max once the 10 s window is full
  if (samples >= AVG_N) {
    if (mmSince == 0 && timeValid()) mmSince = time(nullptr);
    mmTemp.add(avgTemp);
    mmHum.add(avgHum);
    if (soilPct >= 0) mmSoil.add(soilPct);
  }
}

// ----------------------------------------------------------------------------
//  ESP-NOW link to the tent camera (see gg_now.h)
// ----------------------------------------------------------------------------
const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
uint8_t camMac[6];
bool camKnown = false;
uint32_t lastCtrlMs = 0;            // millis() of the last answer from the camera, 0 = none yet
bool camWifi = false;               // camera reports WiFi up

portMUX_TYPE rxMux = portMUX_INITIALIZER_UNLOCKED;
GgCtrl rxCtrl;
uint8_t rxMac[6];
volatile bool rxNew = false;

volatile uint32_t txOk = 0, txFail = 0;
uint32_t seq = 0;
uint8_t channel = 1;
uint32_t lastScanMs = 0;
uint16_t rescans = 0, fallbacks = 0;

uint32_t lastCmdId = 0, ackId = 0;
uint8_t ackResult = 0;
int16_t ackValue = 0;
bool sendNow = false;               // answer a command right away
uint32_t restartAt = 0;

// WiFi (OTA) mode
bool wifiMode = false, wifiFallback = false, otaStarted = false;
uint32_t wifiUntil = 0, wifiTryMs = 0;

bool camLinkOk() { return lastCtrlMs && millis() - lastCtrlMs < GG_CAM_LOST_MS; }

// runs in the WiFi task: only copy, the loop does the work
void onNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (!ggValid(data, len, GG_CTRL, sizeof(GgCtrl))) return;
  portENTER_CRITICAL(&rxMux);
  memcpy(&rxCtrl, data, sizeof(rxCtrl));
  memcpy(rxMac, mac, 6);
  rxNew = true;
  portEXIT_CRITICAL(&rxMux);
}

void onNowSent(const uint8_t *mac, esp_now_send_status_t st) {
  if (memcmp(mac, BCAST, 6) == 0) return;    // broadcasts are never acknowledged
  if (st == ESP_NOW_SEND_SUCCESS) txOk++; else txFail++;
}

void addPeer(const uint8_t *mac) {
  if (esp_now_is_peer_exist(mac)) return;
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = 0;                    // = whatever channel the radio is on
  p.ifidx = WIFI_IF_STA;
  p.encrypt = false;
  esp_now_add_peer(&p);
}

// The camera's WiFi decides the channel. Find the router's channel by scanning for our SSID;
// if it is not visible, step through the channels until the camera answers.
void findChannel() {
  uint32_t prev = bcStage;
  stage(70);
  int n = WiFi.scanNetworks(false, false, false, 120, 0, WIFI_SSID);
  int best = -1, bestRssi = -1000;
  for (int i = 0; i < n; i++)
    if (WiFi.SSID(i) == WIFI_SSID && WiFi.RSSI(i) > bestRssi) { bestRssi = WiFi.RSSI(i); best = WiFi.channel(i); }
  WiFi.scanDelete();
  channel = best > 0 ? best : channel % 13 + 1;
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  lastScanMs = millis();
  Serial.printf("ESP-NOW channel %u (%s)\n", channel, best > 0 ? "router found" : "sweeping");
  stage(prev);
}

inline int16_t to10(float v) { return isnan(v) ? GG_NO_VAL : (int16_t)lroundf(v * 10); }
inline int16_t toInt(float v) { return isnan(v) ? GG_NO_VAL : (int16_t)lroundf(v); }

void sendState() {
  GgState s = {};
  ggHeader(s.h, GG_STATE);
  s.seq = ++seq;
  s.uptime = millis() / 1000;
  s.flags = (samples < AVG_N ? GG_F_WARMING_UP : 0) | (!isnan(avgTemp) ? GG_F_DHT_OK : 0) |
            (wifiMode ? GG_F_WIFI : 0) | (darThisBoot ? GG_F_DAR_BOOT : 0) | (oledOk ? GG_F_OLED_OK : 0) |
            (ggOtaPending ? GG_F_OTA_PENDING : 0);
  s.temp10 = to10(avgTemp);
  s.hum10 = to10(avgHum);
  s.soilPct = soilPct;
  s.soilMv = isnan(avgRaw) ? 0 : (uint16_t)lroundf(avgRaw);
  s.dryMv = dryRaw;
  s.wetMv = wetRaw;
  s.threshold = alertThreshold;
  s.tLo10 = to10(mmTemp.lo); s.tHi10 = to10(mmTemp.hi);
  s.hLo10 = to10(mmHum.lo);  s.hHi10 = to10(mmHum.hi);
  s.sLo = toInt(mmSoil.lo);  s.sHi = toInt(mmSoil.hi);
  s.mmSince = mmSince;
  for (int i = 0; i < DHT_RESULTS && i < 6; i++) s.dhtCount[i] = dhtResultCount[i];
  s.dhtErrors = dhtErrors;
  s.dhtLastFail = dhtLastFail;
  s.dhtLastFailAgo = dhtLastFailMs ? (millis() - dhtLastFailMs) / 1000 : 0;
  s.dhtOkAgo = (millis() - dhtLastOkMs) / 1000;
  s.dhtStreak = dhtFailStreak;
  s.dhtRests = dhtRests;
  s.darState = darState <= DAR_NO_HELP ? darState : 0;
  s.darEpoch = darEpoch;
  s.resetReason = (uint8_t)esp_reset_reason();
  s.lastStage = lastStage;
  s.lastUptime = lastUptime;
  s.freeHeap = ESP.getFreeHeap();
  s.minHeap = ESP.getMinFreeHeap();
  s.maxAlloc = ESP.getMaxAllocHeap();
  size_t cdAddr = 0, cdSize = 0;
  s.coredump = esp_core_dump_image_get(&cdAddr, &cdSize) == ESP_OK ? cdSize : 0;
  s.txOk = txOk;
  s.txFail = txFail;
  s.ip = wifiMode && WiFi.status() == WL_CONNECTED ? (uint32_t)WiFi.localIP() : 0;
  s.channel = channel;
  s.ackId = ackId;
  s.ackResult = ackResult;
  s.ackValue = ackValue;
  s.legacyReportHour = legacyReportHour;
  s.legacyWatered = legacyWatered;
  s.legacyReportKey = legacyReportKey;
  strncpy(s.restartCause, ggLastCause, sizeof(s.restartCause) - 1);
  s.rescans = rescans;
  s.fallbacks = fallbacks;
  s.build = GG_BUILD;
  s.sensorFlags = (shtOk ? GG_S_SHT45 : 0) | (stemmaOk ? GG_S_STEMMA : 0);
  s.soilTemp10 = to10(soilTemp);
  s.soilMvRaw = isnan(soilEma) ? 0 : (uint16_t)lroundf(soilEma);
  s.i2cRecoveries = i2cRecoveries;
  // unicast once the camera is known (gives a delivery report); broadcast while it is lost,
  // so a replaced camera is found as well
  esp_now_send(camKnown && camLinkOk() ? camMac : BCAST, (const uint8_t *)&s, sizeof(s));
}

// ---------------- WiFi / OTA mode ----------------
void wifiStart(uint32_t ms, bool fallback) {
  wifiUntil = millis() + ms;
  wifiFallback = fallback;
  if (wifiMode) return;
  if (fallback) fallbacks++;
  Serial.printf("Joining WiFi for OTA (%s)\n", fallback ? "camera not answering" : "requested");
  wifiMode = true;
  otaStarted = false;
  wifiTryMs = millis();
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void wifiStop() {
  if (!wifiMode) return;
  Serial.println("Leaving WiFi, ESP-NOW only");
  if (otaStarted) ArduinoOTA.end();
  otaStarted = false;
  wifiMode = wifiFallback = false;
  WiFi.disconnect(false, false);
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
}

void maintainLink() {
  uint32_t now = millis();
  if (wifiMode) {
    if (WiFi.status() == WL_CONNECTED) {
      channel = WiFi.channel();          // the router's channel = the camera's channel
      if (!otaStarted) {
        ArduinoOTA.begin();
        otaStarted = true;
        Serial.printf("OTA ready: %s.local / %s\n", SENSOR_HOSTNAME, WiFi.localIP().toString().c_str());
      }
    } else if (now - wifiTryMs >= 20000) {
      wifiTryMs = now;
      WiFi.disconnect(false, false);
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
    bool camBack = wifiFallback && camLinkOk();
    if (camBack || (!wifiFallback && (int32_t)(now - wifiUntil) >= 0)) wifiStop();
    return;
  }
  // camera silent for 5 min (or never seen since boot): stay reachable for an update
  if (now - lastCtrlMs >= GG_FALLBACK_WIFI_MS && now >= GG_FALLBACK_WIFI_MS) { wifiStart(0, true); return; }
  // camera silent: the router (and with it the camera) may have changed channel
  if (!camLinkOk() && now - lastScanMs >= 20000) { rescans++; findChannel(); }
}

// ---------------- commands from the camera ----------------
void runCommand(uint8_t cmd, int16_t arg) {
  ackValue = 0;
  switch (cmd) {
    case GG_CMD_CAL_WET:
    case GG_CMD_CAL_DRY: {
      // calibrate on the 10 s mean (the EMA may still be catching up right after watering)
      float ring = rawRing.avg();
      if (samples < AVG_N || isnan(ring)) { ackResult = GG_RES_WARMING_UP; return; }
      float comp = soilComp();          // calibration points are stored temperature-compensated too
      int raw = lroundf(ring - comp);
      ackValue = raw;
      bool wet = cmd == GG_CMD_CAL_WET;
      if (abs(raw - (wet ? dryRaw : wetRaw)) < 150) { ackResult = GG_RES_TOO_CLOSE; return; }
      (wet ? wetRaw : dryRaw) = raw;
      soilEma = ring;
      avgRaw = ring - comp;
      saveSettings();
      soilPct = rawToPct(avgRaw);
      ackResult = GG_RES_OK;
      return;
    }
    case GG_CMD_SET_THRESHOLD:
      if (arg < 5 || arg > 95) { ackResult = GG_RES_BAD_ARG; return; }
      alertThreshold = arg;
      saveSettings();
      ackResult = GG_RES_OK;
      return;
    case GG_CMD_RESET_MINMAX:
      mmTemp.reset(); mmHum.reset(); mmSoil.reset();
      mmSince = timeValid() ? time(nullptr) : 0;
      saveMinMax();
      ackResult = GG_RES_OK;
      return;
    case GG_CMD_OTA:
      wifiStart(constrain((int)arg, 1, 60) * 60000UL, false);
      ackResult = GG_RES_OK;
      return;
    case GG_CMD_RESTART:
      persistAll();
      restartAt = millis() + 500;      // send the answer first
      ackResult = GG_RES_OK;
      return;
    default:
      ackResult = GG_RES_UNKNOWN;
  }
}

void handleCtrl() {
  if (!rxNew) return;
  GgCtrl c;
  uint8_t mac[6];
  portENTER_CRITICAL(&rxMux);
  c = rxCtrl;
  memcpy(mac, rxMac, 6);
  rxNew = false;
  portEXIT_CRITICAL(&rxMux);

  if (!camKnown || memcmp(mac, camMac, 6) != 0) {
    memcpy(camMac, mac, 6);
    camKnown = true;
    addPeer(camMac);
    Serial.printf("Camera %02X:%02X:%02X:%02X:%02X:%02X on channel %u\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], channel);
  }
  lastCtrlMs = millis() ? millis() : 1;
  camWifi = c.camWifi;
  if (c.epoch > 1700000000 && labs((long)time(nullptr) - (long)c.epoch) > 2) {   // the camera has NTP
    struct timeval tv = {(time_t)c.epoch, 0};
    settimeofday(&tv, nullptr);
  }
  if (c.cmdId && c.cmdId != lastCmdId) {
    lastCmdId = c.cmdId;
    runCommand(c.cmd, c.arg);
    ackId = c.cmdId;
    sendNow = true;
  }
}

const char *linkLabel() {
  if (wifiMode) return WiFi.status() == WL_CONNECTED ? "OTA" : "WiFi";
  return camLinkOk() ? "LINK" : " -- ";
}

// ---- trend memory for the display: one value per minute, last 2 hours ----
constexpr int TR_N = 120;
int16_t trTemp[TR_N], trHum[TR_N], trSoil[TR_N];   // temp/hum x10, soil %; GG_NO_VAL = none
int trHead = 0, trCount = 0;

void recordTrend() {
  trTemp[trHead] = isnan(avgTemp) ? GG_NO_VAL : (int16_t)lroundf(avgTemp * 10);
  trHum[trHead] = isnan(avgHum) ? GG_NO_VAL : (int16_t)lroundf(avgHum * 10);
  trSoil[trHead] = soilPct < 0 ? GG_NO_VAL : soilPct;
  trHead = (trHead + 1) % TR_N;
  if (trCount < TR_N) trCount++;
}

inline int16_t trAt(const int16_t *r, int i) { return r[(trHead - trCount + i + TR_N) % TR_N]; }   // 0 = oldest

// +1 rising, -1 falling, 0 steady: now against 15 minutes ago
int trendOf(const int16_t *r, int16_t step) {
  if (trCount < 16) return 0;
  int16_t a = trAt(r, trCount - 16), b = trAt(r, trCount - 1);
  if (a == GG_NO_VAL || b == GG_NO_VAL) return 0;
  return b - a >= step ? 1 : (a - b >= step ? -1 : 0);
}

// ----------------------------------------------------------------------------
//  OLED (128x64, mounted upside down -> setRotation(2)). Pages: soil, temperature,
//  humidity, VPD, leaf; each with an icon, a trend arrow, a 2 h mini graph and min/max.
// ----------------------------------------------------------------------------
constexpr int FOOT_Y = 55;           // footer text row (one pixel room for the burn-in shift)

void centerText(const String &s, int y, int size) {
  int16_t x1, y1; uint16_t w, h;
  oled.setTextSize(size);
  oled.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  oled.setCursor((128 - w) / 2, y);
  oled.print(s);
}

// three bars = camera link, X = no link, W/w = in WiFi for an update (w: still connecting)
void linkIcon(int x, int y) {
  if (wifiMode) {
    oled.setTextSize(1);
    oled.setCursor(x + 2, y);
    oled.print(WiFi.status() == WL_CONNECTED ? "W" : "w");
  } else if (camLinkOk()) {
    for (int i = 0; i < 3; i++) oled.fillRect(x + i * 3, y + 7 - (2 + i * 2), 2, 2 + i * 2, SSD1306_WHITE);
  } else {
    oled.drawLine(x + 1, y + 1, x + 6, y + 6, SSD1306_WHITE);
    oled.drawLine(x + 1, y + 6, x + 6, y + 1, SSD1306_WHITE);
  }
}

void header(const char *title) {
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print(title);
  if (timeValid()) {                 // clock from the camera's NTP time
    time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    char b[6];
    snprintf(b, sizeof(b), "%02d:%02d", lt.tm_hour, lt.tm_min);
    oled.setCursor(85, 0);
    oled.print(b);
  }
  linkIcon(118, 0);
  // dotted separator, the dots swap every minute: each pixel is lit only half the time
  for (int x = (millis() / 60000) & 1; x < 128; x += 2) oled.drawPixel(x, 10, SSD1306_WHITE);
}

void footerMinMax(float lo, float hi, int dec, const char *unit) {
  String s = "min " + fmt(lo, dec, unit) + "  max " + fmt(hi, dec, unit);
  centerText(s, FOOT_Y, 1);
}

// big value: integer part large, decimals + unit small (e.g. "24" ".1°C"), centered in x0..x1
void bigValue(float v, int dec, const char *unit, int x0, int x1, int y) {
  String big, small;
  if (isnan(v)) {
    big = "--";
  } else {
    String s = String(v, dec);
    int dot = s.indexOf('.');
    big = dot < 0 ? s : s.substring(0, dot);
    small = dot < 0 ? String("") : s.substring(dot);
  }
  small += unit;
  int wBig = big.length() * 18;
  int wSmall = 0;
  for (unsigned i = 0; i < small.length(); i++) wSmall += (uint8_t)small[i] == 248 ? 6 : 12;   // degree sign small
  int x = x0 + (x1 - x0 - wBig - wSmall) / 2;
  oled.setTextSize(3);
  oled.setCursor(x, y);
  oled.print(big);
  x += wBig;
  for (unsigned i = 0; i < small.length(); i++) {   // size 2, bottom-aligned with the big digits
    bool deg = (uint8_t)small[i] == 248;
    oled.setTextSize(deg ? 1 : 2);
    oled.setCursor(x, deg ? y + 7 : y + 7);
    oled.write(small[i]);
    x += deg ? 6 : 12;
  }
}

void trendArrow(int x, int y, int dir) {
  if (dir > 0) oled.fillTriangle(x + 3, y, x, y + 5, x + 6, y + 5, SSD1306_WHITE);
  else if (dir < 0) oled.fillTriangle(x, y, x + 6, y, x + 3, y + 5, SSD1306_WHITE);
}

// mini graph of the last 2 h in x0..x0+w-1, y0..y0+h-1. minRange keeps noise flat.
void sparkline(const int16_t *r, int x0, int y0, int w, int h, int16_t minRange) {
  int16_t lo = INT16_MAX, hi = INT16_MIN;
  int n = 0;
  for (int i = 0; i < trCount; i++) {
    int16_t v = trAt(r, i);
    if (v == GG_NO_VAL) continue;
    lo = min(lo, v); hi = max(hi, v); n++;
  }
  for (int x = x0; x < x0 + w; x += 4) oled.drawPixel(x, y0 + h - 1, SSD1306_WHITE);   // dotted baseline
  if (n < 2) return;
  if (hi - lo < minRange) { int16_t mid = (hi + lo) / 2; lo = mid - minRange / 2; hi = lo + minRange; }
  int px = -1, py = -1;
  for (int i = 0; i < trCount; i++) {
    int16_t v = trAt(r, i);
    if (v == GG_NO_VAL) { px = -1; continue; }
    int x = x0 + (TR_N - trCount + i) * (w - 1) / (TR_N - 1);     // right edge = now, 2 h wide
    int y = y0 + (h - 1) - (int32_t)(v - lo) * (h - 1) / (hi - lo);
    if (px >= 0) oled.drawLine(px, py, x, y, SSD1306_WHITE);
    else oled.drawPixel(x, y, SSD1306_WHITE);
    px = x; py = y;
  }
}

// ---- icons (left column, x 2..21) ----
// half widths of the drop shape: tip at ty, circle (cx, cy, r) below
float dropHalf(int row, int ty, int cy, float r) {
  float hw = 0;
  if (row >= ty && row <= cy) hw = (row - ty) * r / (cy - ty);
  float d = row - cy;
  if (fabsf(d) <= r) hw = max(hw, sqrtf(r * r - d * d));
  return hw;
}

// water drop, filled from the bottom to pct (hollow = just the outline)
void dropIcon(int x, int y, int pct, bool hollow) {
  const int cx = x + 9, ty = y, cy = y + 18;
  const float ro = 8.5f, ri = 6.5f;
  for (int row = ty; row <= cy + 9; row++) {
    float ho = dropHalf(row, ty, cy, ro);
    float hi = dropHalf(row, ty + 3, cy, ri);
    if (ho < 0.5f) continue;
    oled.drawFastHLine(lroundf(cx - ho), row, lroundf(2 * ho) + 1, SSD1306_WHITE);
    bool filled = !hollow && pct >= 0 && row >= cy + ri - (ri + (cy - ty - 3)) * pct / 100.0f;
    if (hi >= 0.5f && !filled) oled.drawFastHLine(lroundf(cx - hi), row, lroundf(2 * hi) + 1, SSD1306_BLACK);
  }
}

// thermometer, mercury from 10 to 35 °C
void thermoIcon(int x, int y, float t) {
  const int cx = x + 9;
  oled.drawRoundRect(cx - 3, y, 7, 22, 3, SSD1306_WHITE);
  oled.fillCircle(cx, y + 24, 5, SSD1306_WHITE);
  oled.fillRect(cx - 2, y + 19, 5, 4, SSD1306_BLACK);            // open the tube into the bulb
  oled.drawFastVLine(cx - 3, y + 19, 2, SSD1306_WHITE);
  oled.drawFastVLine(cx + 3, y + 19, 2, SSD1306_WHITE);
  if (!isnan(t)) {
    int top = y + 20 - lroundf(constrain((t - 10) / 25.0f, 0.0f, 1.0f) * 17);
    oled.fillRect(cx - 1, top, 3, y + 23 - top, SSD1306_WHITE);
  }
  for (int i = 0; i < 4; i++) oled.drawFastHLine(cx + 5, y + 3 + i * 5, 2, SSD1306_WHITE);   // scale
}

// cloud with rain
void cloudIcon(int x, int y) {
  const int cx = x + 10, cy = y + 9;
  oled.fillCircle(cx - 5, cy + 1, 4, SSD1306_WHITE);
  oled.fillCircle(cx + 1, cy - 2, 6, SSD1306_WHITE);
  oled.fillCircle(cx + 6, cy + 1, 4, SSD1306_WHITE);
  oled.fillRect(cx - 5, cy + 1, 12, 5, SSD1306_WHITE);
  int phase = (millis() / 250) % 3;                      // falling drops
  for (int i = 0; i < 3; i++) {
    int dx = cx - 5 + i * 5, dy = cy + 9 + ((phase + i) % 3) * 4;
    oled.drawLine(dx, dy, dx - 1, dy + 2, SSD1306_WHITE);
  }
}

// VPD dial: 0 .. 2 kPa over a half circle, ticks at the stage limits, sweet spot drawn thick
void vpdGauge(int cx, int cy, int r, float vpd) {
  auto pt = [&](float kpa, float rad, int &px, int &py) {
    float a = PI - constrain(kpa, 0.0f, 2.0f) / 2.0f * PI;
    px = cx + lroundf(cosf(a) * rad);
    py = cy - lroundf(sinf(a) * rad);
  };
  for (float k = 0; k <= 2.0001f; k += 0.02f) {
    int px, py;
    pt(k, r, px, py);
    oled.drawPixel(px, py, SSD1306_WHITE);
    if (k >= 0.8f && k <= 1.6f) { pt(k, r - 1, px, py); oled.drawPixel(px, py, SSD1306_WHITE); pt(k, r - 2, px, py); oled.drawPixel(px, py, SSD1306_WHITE); }
  }
  for (float k : {0.4f, 0.8f, 1.2f, 1.6f}) {
    int x1, y1, x2, y2;
    pt(k, r + 1, x1, y1);
    pt(k, r + 4, x2, y2);
    oled.drawLine(x1, y1, x2, y2, SSD1306_WHITE);
  }
  if (!isnan(vpd)) {
    int nx, ny;
    pt(vpd, r - 5, nx, ny);
    oled.drawLine(cx, cy, nx, ny, SSD1306_WHITE);
    pt(vpd, r - 6, nx, ny);
    oled.drawLine(cx + 1, cy, nx, ny, SSD1306_WHITE);
  }
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);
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

// grow = 0..1 (boot animation), sway in degrees (leaf page)
void drawLeaf(float grow, float sway) {
  const int bx = 64, by = 44;
  const float leaflets[][2] = {{0, 30}, {-35, 26}, {35, 26}, {-70, 20}, {70, 20}, {-108, 11}, {108, 11}};
  for (auto &l : leaflets) drawLeaflet(bx, by, l[0] + sway * (1 + fabsf(l[0]) / 60), l[1] * grow);
  oled.fillRect(bx - 1, by, 2, lroundf(10 * grow), SSD1306_WHITE);
}

void drawLeafPage() {
  drawLeaf(1, 4 * sinf(millis() * (2 * PI / 2600)));   // gentle sway, one cycle in 2.6 s
  centerText("~ stay green ~", FOOT_Y, 1);
}

void renderPage(int page, bool blink) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  switch (page) {
    case 0: {
      bool dry = soilPct >= 0 && soilPct < alertThreshold;
      header("SOIL MOISTURE");
      dropIcon(2, 13, soilPct, dry && !blink);           // empty, blinking drop when it is time to water
      bigValue(soilPct < 0 ? NAN : soilPct, 0, "%", 24, 118, 15);
      if (soilPct >= 0) trendArrow(120, 18, trendOf(trSoil, 2));
      if (soilPct >= 0) {
        oled.drawRoundRect(4, 42, 120, 9, 3, SSD1306_WHITE);
        oled.fillRect(6, 44, 116 * soilPct / 100, 5, SSD1306_WHITE);
        int tx = 4 + 120 * alertThreshold / 100;
        oled.drawFastVLine(tx, 40, 13, SSD1306_WHITE);
      }
      if (dry) { if (blink) centerText("!! WATER ME !!", FOOT_Y, 1); }
      else footerMinMax(mmSoil.lo, mmSoil.hi, 0, "%");
      break;
    }
    case 1: {
      header("TEMPERATURE");
      thermoIcon(2, 13, avgTemp);
      char unit[3] = {(char)248, 'C', 0};
      bigValue(avgTemp, 1, unit, 24, 118, 15);
      if (!isnan(avgTemp)) trendArrow(120, 18, trendOf(trTemp, 4));
      sparkline(trTemp, 26, 41, 98, 12, 10);
      footerMinMax(mmTemp.lo, mmTemp.hi, 1, "");
      break;
    }
    case 2:
      header("AIR HUMIDITY");
      cloudIcon(1, 14);
      bigValue(avgHum, 1, "%", 24, 118, 15);
      if (!isnan(avgHum)) trendArrow(120, 18, trendOf(trHum, 20));
      sparkline(trHum, 26, 41, 98, 12, 20);
      footerMinMax(mmHum.lo, mmHum.hi, 0, "%");
      break;
    case 3: {
      float vpd = calcVpd(avgTemp, avgHum);
      header("VPD (LEAF)");
      vpdGauge(33, 48, 28, vpd);
      oled.setTextSize(2);
      oled.setCursor(70, 18);
      oled.print(fmt(vpd, 2, ""));
      oled.setTextSize(1);
      oled.setCursor(76, 37);
      oled.print("kPa");
      centerText(vpdStage(vpd), FOOT_Y, 1);
      break;
    }
    default:
      drawLeafPage();
      break;
  }
}

// Burn-in protection: the whole picture moves by one pixel every 3 minutes (4 positions).
// The rotation is 180°, so shifting the physical buffer left/up moves the picture right/down.
void present() {
  uint8_t *b = oled.getBuffer();
  int phase = (millis() / 180000) % 4;
  if (phase == 1 || phase == 2)
    for (int p = 0; p < 8; p++) { memmove(b + p * 128, b + p * 128 + 1, 127); b[p * 128 + 127] = 0; }
  if (phase >= 2)
    for (int x = 0; x < 128; x++) {
      uint64_t col = 0;
      for (int p = 0; p < 8; p++) col |= (uint64_t)b[p * 128 + x] << (8 * p);
      col >>= 1;
      for (int p = 0; p < 8; p++) b[p * 128 + x] = col >> (8 * p);
    }
  oled.display();
}

void drawPage(int page, bool blink) {
  renderPage(page, blink);
  present();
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
  renderPage(fromPage, blink);                        // what is on screen right now (unshifted)
  memcpy(fbFrom, oled.getBuffer(), sizeof(fbFrom));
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
  present();
}

void bootScreen(const String &line) {
  if (!oledOk) return;
  static bool grown = false;
  for (int f = grown ? 16 : 0; f <= 16; f++) {      // the first time, the leaf grows in
    float g = f / 16.0f;
    oled.clearDisplay();
    drawLeaf(1 - (1 - g) * (1 - g) * (1 - g), 0);
    oled.fillRect(0, FOOT_Y - 1, 128, 64 - FOOT_Y + 1, SSD1306_BLACK);
    centerText(line, FOOT_Y, 1);
    oled.display();
    if (!grown) delay(35);
  }
  grown = true;
}

// ----------------------------------------------------------------------------
//  Setup / loop
// ----------------------------------------------------------------------------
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

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Green Guardian sensor ===");
  ggRestartCauseLoad();
  ggOtaBegin();
  Serial.printf("Reset reason: %s %s\n", resetReasonText(), ggLastCause);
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
  pinMode(PIN_DHT, INPUT_PULLUP);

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
  i2cProbe();                         // SHT45 / STEMMA soil sensor connected?
  // an update the bootloader rolled back shows up once as restart cause (dashboard, Telegram)
  if (const esp_partition_t *bad = esp_ota_get_last_invalid_partition()) {
    prefs.begin("guardian", false);
    if (prefs.getUInt("rbSeen", 0) != bad->address) {
      strlcpy(ggLastCause, "update rolled back", sizeof(ggLastCause));
      prefs.putUInt("rbSeen", bad->address);
    }
    prefs.end();
  }
  setenv("TZ", TZ_INFO, 1);
  tzset();

  // radio: station mode without a connection, on the router's channel
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(SENSOR_HOSTNAME);
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  WiFi.setSleep(false);
  bootScreen("Searching channel...");
  findChannel();
  if (esp_now_init() != ESP_OK) {
    delay(800);
    ggRestart("ESP-NOW init failed");
  }
  esp_now_register_recv_cb(onNowRecv);
  esp_now_register_send_cb(onNowSent);
  addPeer(BCAST);
  bootScreen("Channel " + String(channel));
  delay(1000);

  ArduinoOTA.setHostname(SENSOR_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {
    esp_task_wdt_delete(NULL);   // the upload blocks loop() for a while
    persistAll();
    bootScreen("OTA update...");
  });
  ArduinoOTA.onEnd([] { ggRestartNote("OTA update"); });
  ArduinoOTA.onError([](ota_error_t) { esp_task_wdt_add(NULL); });   // aborted update: watchdog back on

  esp_task_wdt_init(WDT_TIMEOUT_S, true);   // reboot if loop() hangs
  esp_task_wdt_add(NULL);
}

// Heap fragmentation guard: restart if memory gets critically low (settings live in NVS, so nothing is lost)
void checkHeap() {
  if (ESP.getFreeHeap() < 25000 || ESP.getMaxAllocHeap() < 12000) {
    Serial.printf("Low heap (free %u, block %u) - restarting\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    persistAll();
    ggRestart("low heap");
  }
}

void loop() {
  static uint32_t tSample = 0, tPage = 0, tRedraw = 0, tSend = 0, tLink = 0, tPersist = 0, tHeap = 0, tTrend = 0, tI2c = 0;
  uint32_t now = millis();

  feedWdt();
  stage(10);
  handleCtrl();
  stage(11);
  if (otaStarted) ArduinoOTA.handle();

  stage(12);
  if (now - tSample >= 1000) { tSample = now; sampleSensors(); }
  if (samples >= AVG_N && (now - tTrend >= 60000 || !trCount)) { tTrend = now; recordTrend(); }
  stage(13);
  if (sendNow || now - tSend >= GG_STATE_PERIOD_MS) { sendNow = false; tSend = now; sendState(); }
  if (restartAt && (int32_t)(now - restartAt) >= 0) { delay(100); ggRestart("requested by dashboard"); }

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
    } else {
      int pg = PAGE_SEQ[pageSeqIdx];
      uint32_t every = pg == 4 ? 60 : (pg == 2 ? 125 : 500);   // leaf sways, rain falls
      if (now - tRedraw >= every) {
        tRedraw = now;
        drawPage(pg, (now / 500) % 2);
      }
    }
  }

  stage(15);
  if (now - tLink >= 1000) {
    tLink = now;
    maintainLink();
    // a new firmware confirms itself once it talks to the camera (or is in WiFi for an update)
    ggOtaCheck(now > 30000 && (camLinkOk() || (wifiMode && WiFi.status() == WL_CONNECTED)));
  }
  stage(16);
  if (now - tI2c >= 30000) { tI2c = now; i2cProbe(); }
  stage(21);
  if (now - tHeap >= 60000) { tHeap = now; checkHeap(); }
  stage(22);
  if (now - tPersist >= 15UL * 60UL * 1000UL) { tPersist = now; persistAll(); }
  stage(0);
}
