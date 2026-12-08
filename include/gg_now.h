#pragma once
// =============================================================================
//  Green Guardian – ESP-NOW link between the sensor ESP32 (src/) and the tent
//  camera (cam/), which runs WiFi, dashboard and Telegram. Both firmwares
//  include this file, so the packet layout is always the same on both sides.
//
//  sensor -> camera: GgState every GG_STATE_PERIOD_MS (and right after a command)
//  camera -> sensor: GgCtrl as an answer to every state packet (time, commands)
//
//  ESP-NOW only works on the channel the camera's WiFi uses (the router's channel):
//  the sensor finds it by scanning for WIFI_SSID and scans again when the camera
//  stops answering (router switched channels).
// =============================================================================
#include <stdint.h>

#define GG_NOW_MAGIC     0x4E47   // "GN"
#define GG_NOW_VERSION   5   // 2: 32-bit command ids, 3: counters + build id, 4: I2C sensors, 5: soil temp. comp.
#define GG_STATE_PERIOD_MS 2000
#define GG_SENSOR_OFFLINE_MS 15000  // camera: no state for this long = sensor offline
#define GG_CAM_LOST_MS   20000      // sensor: no answer for this long = rescan the channel
#define GG_FALLBACK_WIFI_MS (5UL * 60UL * 1000UL)  // sensor: camera gone this long -> join WiFi for OTA
#define GG_NO_VAL        INT16_MIN

enum GgType : uint8_t { GG_STATE = 1, GG_CTRL = 2 };

// commands camera -> sensor (GgCtrl.cmd)
enum GgCmd : uint8_t {
  GG_CMD_NONE = 0,
  GG_CMD_CAL_WET,        // current reading = 100 %
  GG_CMD_CAL_DRY,        // current reading = 0 %
  GG_CMD_SET_THRESHOLD,  // arg = %
  GG_CMD_RESET_MINMAX,
  GG_CMD_OTA,            // arg = minutes: join WiFi and accept OTA updates
  GG_CMD_RESTART,
};

// command results (GgState.ackResult)
enum GgResult : uint8_t {
  GG_RES_OK = 0,
  GG_RES_WARMING_UP,
  GG_RES_TOO_CLOSE,      // calibration point too close to the other one
  GG_RES_BAD_ARG,
  GG_RES_UNKNOWN,
};

// flags in GgState.flags
#define GG_F_WARMING_UP   0x01
#define GG_F_DHT_OK       0x02
#define GG_F_WIFI         0x04   // sensor is in WiFi (OTA mode or fallback)
#define GG_F_DAR_BOOT     0x08   // this boot was the DHT22 auto-restart
#define GG_F_OLED_OK      0x10
#define GG_F_OTA_PENDING  0x20   // new firmware still on probation (gg_ota.h)

// GgState.sensorFlags
#define GG_S_SHT45   0x01   // climate from an SHT45 (else DHT22)
#define GG_S_STEMMA  0x02   // soil from an Adafruit STEMMA soil sensor (else the analog one)

#pragma pack(push, 1)
struct GgHeader {
  uint16_t magic;
  uint8_t version;
  uint8_t type;
};

struct GgState {
  GgHeader h;
  uint32_t seq;
  uint32_t uptime;           // s
  uint8_t flags;
  int16_t temp10, hum10;     // 10 s averages x10, GG_NO_VAL = no reading
  int8_t soilPct;            // -1 = no reading
  uint16_t soilMv;           // smoothed (EMA)
  uint16_t dryMv, wetMv;
  uint8_t threshold;
  int16_t tLo10, tHi10, hLo10, hHi10, sLo, sHi;   // min/max, GG_NO_VAL = none yet
  uint32_t mmSince;
  // DHT22 diagnostics
  uint32_t dhtCount[6];      // ok, line stuck low, no answer, answer broke off, data broke off, checksum
  uint32_t dhtErrors;
  uint8_t dhtLastFail;
  uint32_t dhtLastFailAgo, dhtOkAgo, dhtStreak, dhtRests;
  uint8_t darState;
  uint32_t darEpoch;
  // health
  uint8_t resetReason;       // esp_reset_reason_t
  uint32_t lastStage, lastUptime;
  uint32_t freeHeap, minHeap, maxAlloc, coredump;
  uint32_t txOk, txFail;     // ESP-NOW deliveries to the camera since boot
  uint32_t ip;               // sensor's IP while it is in WiFi, else 0
  uint8_t channel;
  // answer to the last command
  uint32_t ackId;
  uint8_t ackResult;
  int16_t ackValue;
  // settings the sensor firmware kept before the camera took over (adopted once by the camera)
  int8_t legacyReportHour;   // -2 = none
  uint32_t legacyWatered;
  int32_t legacyReportKey;
  char restartCause[24];     // why the firmware restarted itself (gg_restart.h), "" = unknown
  uint16_t rescans;          // channel searches because the camera did not answer
  uint16_t fallbacks;        // times the sensor joined WiFi by itself (camera silent 5 min)
  uint32_t build;            // firmware build id (gg_build.h)
  uint8_t sensorFlags;       // GG_S_* : which sensors are in use
  uint16_t i2cRecoveries;    // times the I2C bus had to be freed
  int16_t soilTemp10;        // estimated soil temperature x10 (smoothed air temperature), GG_NO_VAL = none
  uint16_t soilMvRaw;        // soil reading before the temperature compensation (soilMv is after)
};

struct GgCtrl {
  GgHeader h;
  uint32_t epoch;            // camera's clock, 0 = no NTP yet
  uint8_t camWifi;           // camera has WiFi
  uint32_t cmdId;            // random for every new command (stays unique across restarts), 0 = none
  uint8_t cmd;
  int16_t arg;
};
#pragma pack(pop)

static_assert(sizeof(GgState) <= 250, "ESP-NOW payload is limited to 250 bytes");
static_assert(sizeof(GgCtrl) <= 250, "ESP-NOW payload is limited to 250 bytes");

inline void ggHeader(GgHeader &h, GgType type) {
  h.magic = GG_NOW_MAGIC;
  h.version = GG_NOW_VERSION;
  h.type = type;
}

inline bool ggValid(const uint8_t *data, int len, GgType type, int size) {
  if (len != size) return false;
  const GgHeader *h = (const GgHeader *)data;
  return h->magic == GG_NOW_MAGIC && h->version == GG_NOW_VERSION && h->type == type;
}
