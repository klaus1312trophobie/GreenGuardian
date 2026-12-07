#pragma once
// =============================================================================
//  Green Guardian – tent camera settings (cam/). Every value can be overridden
//  in config.h (see config.example.h).
// =============================================================================

// The camera now is the hub (WiFi, dashboard, Telegram) and answers as
// http://<HOSTNAME>.local; the sensor talks to it via ESP-NOW (gg_now.h).

// --- Camera behaviour ---
#ifndef CAM_PHOTO_HOUR
#define CAM_PHOTO_HOUR         13    // daily Telegram photo at 13:00, -1 = off
#endif
#ifndef CAM_SNAPSHOT_MAX_AGE_S
#define CAM_SNAPSHOT_MAX_AGE_S 600   // dashboard picture is refreshed at most every 10 min
#endif
#ifndef CAM_JPEG_QUALITY
#define CAM_JPEG_QUALITY       5     // 0-63, lower = better quality / bigger file
#endif
#ifndef CAM_VFLIP
#define CAM_VFLIP              0     // 1 = picture upside down -> flip
#endif
#ifndef CAM_HMIRROR
#define CAM_HMIRROR            0     // 1 = mirror horizontally
#endif
#ifndef CAM_TELEGRAM_AS_FILE
#define CAM_TELEGRAM_AS_FILE   0     // 1 = send as document (Telegram keeps the original JPEG untouched)
#endif
#ifndef CAM_SD_DIR
#define CAM_SD_DIR             "/tent"  // folder on the SD card for the Telegram photos
#endif
