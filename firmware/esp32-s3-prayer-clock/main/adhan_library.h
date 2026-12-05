#pragma once

/*
 * Adhan recording library for the prayer clock.
 *
 * Extra adhan MP3s live on the microSD card in ADHAN_LIBRARY_DIR, so the
 * 8 MB internal partition only ever holds the single built-in adhan and the
 * Eid takbeer. Files can be uploaded from the dashboard or copied onto the
 * card from a computer.
 *
 * The selection (Fajr recording, recording or "random" for the other
 * prayers, recordings kept out of the random rotation) is kept in a small
 * text file in internal storage so it survives restarts and card swaps.
 *
 * This module only uses the C library and POSIX directory functions so it
 * can be unit-tested on the host (see tests/adhan_library_host_test.c).
 */

#include <stdbool.h>
#include <stddef.h>

#define ADHAN_LIBRARY_BUILTIN "builtin"
#define ADHAN_LIBRARY_RANDOM "random"
#define ADHAN_LIBRARY_NAME_MAX 64
#define ADHAN_LIBRARY_PATH_MAX 160
#define ADHAN_LIBRARY_MAX_FILES 40
#define ADHAN_LIBRARY_PRAYER_FAJR 0
/* The Fajr adhan published with the firmware and synced to the SD card. */
#define ADHAN_LIBRARY_SYNCED_FAJR "Fajr adhan (Adhancron).mp3"

typedef struct {
    char name[ADHAN_LIBRARY_NAME_MAX];
    long size;
    bool builtin;
    bool synced;  /* managed by the GitHub sync; cannot be deleted */
    bool fajr_only;  /* never used for the random choice */
    bool rotation;
} adhan_library_entry_t;

typedef struct {
    const char *library_dir;   /* e.g. "/sdcard/adhans" */
    const char *builtin_path;  /* e.g. "/storage/adhan.mp3" */
    const char *config_path;   /* e.g. "/storage/adhanlib.cfg" */
} adhan_library_paths_t;

/* Load the saved selection. Safe to call again after the card is mounted. */
void adhan_library_init(const adhan_library_paths_t *paths);

/* True for a plain file name such as "Makkah Fajr.mp3" (no directories). */
bool adhan_library_valid_name(const char *name);

/*
 * Turn a browser-supplied file name into a safe library name ending in .mp3.
 * Returns false if nothing usable remains.
 */
bool adhan_library_sanitize_name(const char *input, char *output, size_t size);

/* Built-in recording first (when present), then card recordings by name. */
int adhan_library_list(adhan_library_entry_t *entries, int capacity);
int adhan_library_count(void);
bool adhan_library_exists(const char *name);
bool adhan_library_entry_path(const char *name, char *path, size_t size);

/* Current choices, already falling back to the built-in recording. */
void adhan_library_get_selection(
    char fajr[ADHAN_LIBRARY_NAME_MAX], char others[ADHAN_LIBRARY_NAME_MAX]);
bool adhan_library_set_selection(const char *fajr, const char *others);
bool adhan_library_set_rotation(const char *name, bool rotation);
bool adhan_library_in_rotation(const char *name);

/*
 * True for recordings that must only play at Fajr: the one chosen for Fajr,
 * the synced Fajr adhan, and any whose name contains "Fajr".
 */
bool adhan_library_is_fajr_recording(const char *name);

/* Delete a card recording; choices that used it fall back to built-in. */
bool adhan_library_delete(const char *name);
/* Record a newly uploaded file (enables it for rotation). */
void adhan_library_added(const char *name);

/*
 * Record that the synced Fajr adhan is on the card. On its first install,
 * or when no Fajr recording has been chosen yet (a new or wiped clock), it
 * becomes the Fajr choice and is kept out of the random rotation. Otherwise
 * the owner's choices are left alone.
 */
void adhan_library_synced_fajr_installed(bool first_install);

/*
 * Choose the recording for a prayer (0 = Fajr ... 4 = Isha). For a random
 * choice, random_value picks from the rotation, avoiding an immediate repeat.
 * Returns false only when no recording exists at all.
 */
bool adhan_library_choose(
    int prayer_index, unsigned random_value,
    char *name, size_t name_size);

/*
 * The recording that attached playback and /audio/adhan.mp3 use. It stays
 * fixed until the next adhan is prepared, so speakers that fetch the file in
 * several byte ranges always receive the same recording.
 */
bool adhan_library_prepare(const char *name);
bool adhan_library_prepare_for_prayer(int prayer_index, unsigned random_value);
void adhan_library_current_path(char *path, size_t size);
void adhan_library_current_name(char *name, size_t size);
