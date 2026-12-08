#pragma once
// =============================================================================
//  Green Guardian – firmware build identification (compile time). Include in ONE .cpp.
// =============================================================================
#include <stdint.h>

constexpr uint32_t ggFnv(const char *s, uint32_t h = 2166136261u) {
  return *s ? ggFnv(s + 1, (h ^ (uint8_t)*s) * 16777619u) : h;
}

#define GG_BUILD_TEXT __DATE__ " " __TIME__
constexpr uint32_t GG_BUILD = ggFnv(GG_BUILD_TEXT);   // short id, also sent by the sensor
