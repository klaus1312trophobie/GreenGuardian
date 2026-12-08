#pragma once
// =============================================================================
//  Green Guardian – rollback protection for over-the-air updates. Include in ONE .cpp.
//
//  The bootloader starts a freshly updated firmware "on probation". The core would accept
//  it right away; here the firmware accepts itself only once it really works (the caller's
//  "healthy" condition, e.g. WiFi up). If it crashes or hangs before that, or does not become
//  healthy within GG_OTA_CONFIRM_MS, the bootloader starts the previous firmware again.
// =============================================================================
#include <Arduino.h>
#include <esp_ota_ops.h>

extern "C" bool verifyRollbackLater() { return true; }   // overrides the core's weak default

static bool ggOtaPending = false;     // this firmware is on probation
constexpr uint32_t GG_OTA_CONFIRM_MS = 10UL * 60UL * 1000UL;

// call once at the start of setup()
inline void ggOtaBegin() {
  const esp_partition_t *p = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  ggOtaPending = p && esp_ota_get_state_partition(p, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

// call regularly; returns true once, when the firmware has just been confirmed
inline bool ggOtaCheck(bool healthy) {
  if (!ggOtaPending) return false;
  if (healthy) {
    esp_ota_mark_app_valid_cancel_rollback();
    ggOtaPending = false;
    return true;
  }
  if (millis() > GG_OTA_CONFIRM_MS) esp_ota_mark_app_invalid_rollback_and_reboot();   // back to the old one
  return false;
}

inline const char *ggOtaStateText() {
  const esp_partition_t *p = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (!p || esp_ota_get_state_partition(p, &st) != ESP_OK) return "flashed via USB";
  switch (st) {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "on probation";
    case ESP_OTA_IMG_VALID:          return "confirmed";
    case ESP_OTA_IMG_INVALID:        return "invalid";
    case ESP_OTA_IMG_ABORTED:        return "aborted";
    default:                         return "undefined";
  }
}
