#pragma once

typedef enum {
    AUDIO_TRACK_ADHAN = 0,
    AUDIO_TRACK_EID_TAKBEER,
} audio_track_t;

#define ADHAN_STORAGE_BASE_PATH "/storage"
#define ADHAN_AUDIO_PATH ADHAN_STORAGE_BASE_PATH "/adhan.mp3"
#define ADHAN_UPLOAD_PATH ADHAN_STORAGE_BASE_PATH "/adhan.tmp"
#define TAKBEER_AUDIO_PATH ADHAN_STORAGE_BASE_PATH "/takbeer.mp3"
#define TAKBEER_UPLOAD_PATH ADHAN_STORAGE_BASE_PATH "/takbeer.tmp"

/* Extra adhans live on the microSD card; the selection is kept internally. */
#define ADHAN_SD_BASE_PATH "/sdcard"
#define ADHAN_LIBRARY_DIR ADHAN_SD_BASE_PATH "/adhans"
#define ADHAN_LIBRARY_UPLOAD_PATH ADHAN_LIBRARY_DIR "/upload.tmp"
#define ADHAN_LIBRARY_CONFIG_PATH ADHAN_STORAGE_BASE_PATH "/adhanlib.cfg"
#define ADHAN_LIBRARY_MAX_UPLOAD_BYTES (20 * 1024 * 1024)
#define ADHAN_LIBRARY_SD_RESERVE_BYTES (1024 * 1024)
