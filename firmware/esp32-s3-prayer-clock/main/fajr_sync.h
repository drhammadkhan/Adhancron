#pragma once

#include <stdbool.h>

/*
 * Keeps the Fajr adhan published with the firmware on the microSD card.
 *
 * Once a day (sooner after a failure) the clock reads the published SHA-256,
 * compares it with the copy in the SD card adhan library and downloads the
 * MP3 when it is missing or has changed. The download is verified against
 * the checksum before it replaces the old copy. Nothing happens without an
 * SD card, Wi-Fi, or while an adhan is playing.
 */

typedef bool (*fajr_sync_busy_t)(void);

typedef struct {
    char message[96];
    bool installed;
} fajr_sync_status_t;

void fajr_sync_start(
    const bool *sd_mounted, const bool *wifi_connected, fajr_sync_busy_t busy);
void fajr_sync_get_status(fajr_sync_status_t *status);
