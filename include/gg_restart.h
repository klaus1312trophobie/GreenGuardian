#pragma once
// =============================================================================
//  Green Guardian – remembers WHY the firmware restarted itself. esp_reset_reason()
//  only says "software restart"; the text kept here in RTC memory (survives a
//  restart, not a power cut) names the cause. Include in one .cpp per firmware.
// =============================================================================
#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>

RTC_NOINIT_ATTR static uint32_t ggRcMagic;
RTC_NOINIT_ATTR static char ggRcText[40];
static char ggLastCause[40];        // cause of the restart that started this run ("" = none / unknown)
constexpr uint32_t GG_RC_MAGIC = 0x52435331;
static void (*ggBeforeRestart)() = nullptr;   // e.g. save history / event log first

// call once at the start of setup()
inline void ggRestartCauseLoad() {
  ggLastCause[0] = 0;
  if (ggRcMagic == GG_RC_MAGIC && esp_reset_reason() == ESP_RST_SW) {
    strncpy(ggLastCause, ggRcText, sizeof(ggLastCause) - 1);
    ggLastCause[sizeof(ggLastCause) - 1] = 0;
  }
  ggRcMagic = 0;
}

// note the cause for a restart that happens elsewhere (e.g. ArduinoOTA after an update)
inline void ggRestartNote(const char *why) {
  strncpy(ggRcText, why, sizeof(ggRcText) - 1);
  ggRcText[sizeof(ggRcText) - 1] = 0;
  ggRcMagic = GG_RC_MAGIC;
}

inline void ggRestart(const char *why) {
  ggRestartNote(why);
  if (ggBeforeRestart) ggBeforeRestart();
  Serial.printf("Restarting: %s\n", why);
  delay(200);
  ESP.restart();
}

// "software restart (WiFi down 10 min)"
inline String ggResetText(const char *base, const char *cause) {
  String s = base;
  if (cause && *cause) s += String(" (") + cause + ")";
  return s;
}
