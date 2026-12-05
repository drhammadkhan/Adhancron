#include "adhan_library.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t library_mutex;
static void library_lock(void) {
    if (library_mutex == NULL) library_mutex = xSemaphoreCreateRecursiveMutex();
    if (library_mutex != NULL) xSemaphoreTakeRecursive(library_mutex, portMAX_DELAY);
}
static void library_unlock(void) {
    if (library_mutex != NULL) xSemaphoreGiveRecursive(library_mutex);
}
#else
static void library_lock(void) {}
static void library_unlock(void) {}
#endif

#define CONFIG_LINE_MAX (ADHAN_LIBRARY_NAME_MAX + 16)
#define MAX_EXCLUDED (ADHAN_LIBRARY_MAX_FILES + 1)

static char library_dir[ADHAN_LIBRARY_PATH_MAX];
static char builtin_path[ADHAN_LIBRARY_PATH_MAX];
static char config_path[ADHAN_LIBRARY_PATH_MAX];

static char selected_fajr[ADHAN_LIBRARY_NAME_MAX] = ADHAN_LIBRARY_BUILTIN;
static char selected_others[ADHAN_LIBRARY_NAME_MAX] = ADHAN_LIBRARY_BUILTIN;
static char last_random[ADHAN_LIBRARY_NAME_MAX];
/* True once a Fajr recording has been chosen (by the owner or the first
 * synced install). A wiped or new clock has no choice yet. */
static bool fajr_configured;
static char excluded[MAX_EXCLUDED][ADHAN_LIBRARY_NAME_MAX];
static int excluded_count;
static char current_name[ADHAN_LIBRARY_NAME_MAX] = ADHAN_LIBRARY_BUILTIN;

static adhan_library_entry_t scratch[ADHAN_LIBRARY_MAX_FILES + 1];

static bool file_size(const char *path, long *size) {
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return false;
    if (size != NULL) *size = (long)info.st_size;
    return true;
}

static bool name_char_allowed(char value) {
    return isalnum((unsigned char)value) || value == ' ' || value == '.' ||
        value == '_' || value == '-' || value == '(' || value == ')';
}

static bool has_mp3_suffix(const char *name) {
    const size_t length = strlen(name);
    return length > 4 && strcasecmp(name + length - 4, ".mp3") == 0;
}

bool adhan_library_valid_name(const char *name) {
    if (name == NULL) return false;
    const size_t length = strlen(name);
    if (length < 5 || length >= ADHAN_LIBRARY_NAME_MAX || name[0] == '.' ||
            name[0] == ' ' || !has_mp3_suffix(name)) {
        return false;
    }
    for (size_t index = 0; index < length; index++) {
        if (!name_char_allowed(name[index])) return false;
    }
    return true;
}

bool adhan_library_sanitize_name(const char *input, char *output, size_t size) {
    if (input == NULL || output == NULL || size < 6) return false;
    const char *base = input;
    for (const char *cursor = input; *cursor != '\0'; cursor++) {
        if (*cursor == '/' || *cursor == '\\') base = cursor + 1;
    }
    char stem[ADHAN_LIBRARY_NAME_MAX];
    size_t length = 0;
    bool previous_dash = false;
    const size_t stem_limit =
        (size < sizeof(stem) ? size : sizeof(stem)) - 5; /* room for ".mp3" */
    for (const char *cursor = base; *cursor != '\0' && length < stem_limit; cursor++) {
        char value = *cursor;
        if (!name_char_allowed(value)) value = '-';
        if (value == '-' && previous_dash) continue;
        if (length == 0 && (value == '.' || value == ' ' || value == '-')) continue;
        stem[length++] = value;
        previous_dash = value == '-';
    }
    stem[length] = '\0';
    if (length > 4 && strcasecmp(stem + length - 4, ".mp3") == 0) {
        length -= 4;
        stem[length] = '\0';
    }
    while (length > 0 && (stem[length - 1] == ' ' || stem[length - 1] == '-' ||
            stem[length - 1] == '.')) {
        stem[--length] = '\0';
    }
    if (length == 0) return false;
    snprintf(output, size, "%s.mp3", stem);
    return adhan_library_valid_name(output);
}

static bool path_for(const char *name, char *path, size_t size) {
    if (name == NULL) return false;
    if (strcmp(name, ADHAN_LIBRARY_BUILTIN) == 0) {
        return snprintf(path, size, "%s", builtin_path) < (int)size;
    }
    if (!adhan_library_valid_name(name) || library_dir[0] == '\0') return false;
    return snprintf(path, size, "%s/%s", library_dir, name) < (int)size;
}

bool adhan_library_entry_path(const char *name, char *path, size_t size) {
    return path_for(name, path, size);
}

bool adhan_library_exists(const char *name) {
    char path[ADHAN_LIBRARY_PATH_MAX];
    return path_for(name, path, sizeof(path)) && file_size(path, NULL);
}

static int excluded_index(const char *name) {
    for (int index = 0; index < excluded_count; index++) {
        if (strcmp(excluded[index], name) == 0) return index;
    }
    return -1;
}

static bool contains_fajr(const char *name) {
    for (const char *cursor = name; *cursor != '\0'; cursor++) {
        if (strncasecmp(cursor, "fajr", 4) == 0) return true;
    }
    return false;
}

bool adhan_library_is_fajr_recording(const char *name) {
    if (name == NULL) return false;
    library_lock();
    /* The recording Fajr actually plays: the choice, or built-in if the
     * chosen file is missing. */
    const char *fajr = adhan_library_exists(selected_fajr) ? selected_fajr : ADHAN_LIBRARY_BUILTIN;
    const bool result = strcmp(name, fajr) == 0 ||
        strcmp(name, ADHAN_LIBRARY_SYNCED_FAJR) == 0 || contains_fajr(name);
    library_unlock();
    return result;
}

bool adhan_library_in_rotation(const char *name) {
    library_lock();
    const bool result = excluded_index(name) < 0;
    library_unlock();
    return result;
}

static int compare_entries(const void *left, const void *right) {
    return strcasecmp(
        ((const adhan_library_entry_t *)left)->name,
        ((const adhan_library_entry_t *)right)->name);
}

int adhan_library_list(adhan_library_entry_t *entries, int capacity) {
    if (entries == NULL || capacity <= 0) return 0;
    library_lock();
    int count = 0;
    long size = 0;
    if (builtin_path[0] != '\0' && file_size(builtin_path, &size)) {
        adhan_library_entry_t *entry = &entries[count++];
        memset(entry, 0, sizeof(*entry));
        strlcpy(entry->name, ADHAN_LIBRARY_BUILTIN, sizeof(entry->name));
        entry->size = size;
        entry->builtin = true;
        entry->rotation = excluded_index(ADHAN_LIBRARY_BUILTIN) < 0;
        entry->fajr_only = adhan_library_is_fajr_recording(ADHAN_LIBRARY_BUILTIN);
    }
    const int first_card_entry = count;
    DIR *directory = library_dir[0] != '\0' ? opendir(library_dir) : NULL;
    if (directory != NULL) {
        struct dirent *item;
        while (count < capacity && (item = readdir(directory)) != NULL) {
            if (!adhan_library_valid_name(item->d_name)) continue;
            char path[ADHAN_LIBRARY_PATH_MAX];
            if (!path_for(item->d_name, path, sizeof(path)) ||
                    !file_size(path, &size)) {
                continue;
            }
            adhan_library_entry_t *entry = &entries[count++];
            memset(entry, 0, sizeof(*entry));
            strlcpy(entry->name, item->d_name, sizeof(entry->name));
            entry->size = size;
            entry->synced = strcmp(item->d_name, ADHAN_LIBRARY_SYNCED_FAJR) == 0;
            entry->rotation = excluded_index(item->d_name) < 0;
            entry->fajr_only = adhan_library_is_fajr_recording(item->d_name);
        }
        closedir(directory);
    }
    qsort(entries + first_card_entry, (size_t)(count - first_card_entry),
        sizeof(*entries), compare_entries);
    library_unlock();
    return count;
}

int adhan_library_count(void) {
    library_lock();
    const int count = adhan_library_list(scratch, ADHAN_LIBRARY_MAX_FILES + 1);
    library_unlock();
    return count;
}

static void save_config(void) {
    if (config_path[0] == '\0') return;
    char temporary[ADHAN_LIBRARY_PATH_MAX + 4];
    snprintf(temporary, sizeof(temporary), "%s.tmp", config_path);
    FILE *file = fopen(temporary, "w");
    if (file == NULL) return;
    fprintf(file, "fajr=%s\nfajr_set=%d\nothers=%s\nlast=%s\n",
        selected_fajr, fajr_configured ? 1 : 0, selected_others, last_random);
    for (int index = 0; index < excluded_count; index++) {
        fprintf(file, "norot=%s\n", excluded[index]);
    }
    const bool written = fclose(file) == 0;
    if (!written) {
        remove(temporary);
        return;
    }
    remove(config_path);
    if (rename(temporary, config_path) != 0) remove(temporary);
}

static void set_name(char destination[ADHAN_LIBRARY_NAME_MAX], const char *value) {
    if (value == NULL || (strcmp(value, ADHAN_LIBRARY_BUILTIN) != 0 &&
            strcmp(value, ADHAN_LIBRARY_RANDOM) != 0 &&
            !adhan_library_valid_name(value))) {
        return;
    }
    strlcpy(destination, value, ADHAN_LIBRARY_NAME_MAX);
}

void adhan_library_init(const adhan_library_paths_t *paths) {
    library_lock();
    if (paths != NULL) {
        strlcpy(library_dir, paths->library_dir ? paths->library_dir : "", sizeof(library_dir));
        strlcpy(builtin_path, paths->builtin_path ? paths->builtin_path : "", sizeof(builtin_path));
        strlcpy(config_path, paths->config_path ? paths->config_path : "", sizeof(config_path));
    }
    strlcpy(selected_fajr, ADHAN_LIBRARY_BUILTIN, sizeof(selected_fajr));
    strlcpy(selected_others, ADHAN_LIBRARY_BUILTIN, sizeof(selected_others));
    last_random[0] = '\0';
    excluded_count = 0;
    fajr_configured = false;
    FILE *file = config_path[0] != '\0' ? fopen(config_path, "r") : NULL;
    if (file != NULL) {
        char line[CONFIG_LINE_MAX];
        while (fgets(line, sizeof(line), file) != NULL) {
            line[strcspn(line, "\r\n")] = '\0';
            char *value = strchr(line, '=');
            if (value == NULL) continue;
            *value++ = '\0';
            if (strcmp(line, "fajr") == 0 && strcmp(value, ADHAN_LIBRARY_RANDOM) != 0) {
                set_name(selected_fajr, value);
                /* Older files lack fajr_set: a non-built-in choice was made. */
                if (strcmp(selected_fajr, ADHAN_LIBRARY_BUILTIN) != 0) fajr_configured = true;
            } else if (strcmp(line, "fajr_set") == 0) {
                fajr_configured = fajr_configured || strcmp(value, "1") == 0;
            } else if (strcmp(line, "others") == 0) {
                set_name(selected_others, value);
            } else if (strcmp(line, "last") == 0) {
                set_name(last_random, value);
            } else if (strcmp(line, "norot") == 0 && excluded_count < MAX_EXCLUDED &&
                    (strcmp(value, ADHAN_LIBRARY_BUILTIN) == 0 ||
                        adhan_library_valid_name(value)) &&
                    excluded_index(value) < 0) {
                strlcpy(excluded[excluded_count++], value, ADHAN_LIBRARY_NAME_MAX);
            }
        }
        fclose(file);
    }
    library_unlock();
}

void adhan_library_get_selection(
        char fajr[ADHAN_LIBRARY_NAME_MAX], char others[ADHAN_LIBRARY_NAME_MAX]) {
    library_lock();
    strlcpy(fajr, adhan_library_exists(selected_fajr)
        ? selected_fajr : ADHAN_LIBRARY_BUILTIN, ADHAN_LIBRARY_NAME_MAX);
    strlcpy(others,
        strcmp(selected_others, ADHAN_LIBRARY_RANDOM) == 0 ||
                adhan_library_exists(selected_others)
            ? selected_others : ADHAN_LIBRARY_BUILTIN,
        ADHAN_LIBRARY_NAME_MAX);
    library_unlock();
}

bool adhan_library_set_selection(const char *fajr, const char *others) {
    library_lock();
    bool valid = true;
    if (fajr != NULL && fajr[0] != '\0' && !adhan_library_exists(fajr)) valid = false;
    if (others != NULL && others[0] != '\0' &&
            strcmp(others, ADHAN_LIBRARY_RANDOM) != 0 &&
            !adhan_library_exists(others)) {
        valid = false;
    }
    if (valid) {
        if (fajr != NULL && fajr[0] != '\0') {
            strlcpy(selected_fajr, fajr, sizeof(selected_fajr));
            fajr_configured = true;
        }
        if (others != NULL && others[0] != '\0') strlcpy(selected_others, others, sizeof(selected_others));
        save_config();
    }
    library_unlock();
    return valid;
}

bool adhan_library_set_rotation(const char *name, bool rotation) {
    library_lock();
    bool result = adhan_library_exists(name);
    if (result) {
        const int index = excluded_index(name);
        if (rotation && index >= 0) {
            memmove(excluded[index], excluded[index + 1],
                (size_t)(excluded_count - index - 1) * ADHAN_LIBRARY_NAME_MAX);
            excluded_count--;
        } else if (!rotation && index < 0) {
            if (excluded_count < MAX_EXCLUDED) {
                strlcpy(excluded[excluded_count++], name, ADHAN_LIBRARY_NAME_MAX);
            } else {
                result = false;
            }
        }
        if (result) save_config();
    }
    library_unlock();
    return result;
}

void adhan_library_added(const char *name) {
    adhan_library_set_rotation(name, true);
}

void adhan_library_synced_fajr_installed(bool first_install) {
    library_lock();
    /* Adopt it on its first install, or when no Fajr recording has been
     * chosen yet (a new or wiped clock whose card already holds the file). */
    if ((!first_install && fajr_configured) ||
            !adhan_library_exists(ADHAN_LIBRARY_SYNCED_FAJR)) {
        library_unlock();
        return;
    }
    adhan_library_set_rotation(ADHAN_LIBRARY_SYNCED_FAJR, false);
    adhan_library_set_selection(ADHAN_LIBRARY_SYNCED_FAJR, NULL);
    library_unlock();
}

bool adhan_library_delete(const char *name) {
    if (name == NULL || strcmp(name, ADHAN_LIBRARY_BUILTIN) == 0 ||
            strcmp(name, ADHAN_LIBRARY_SYNCED_FAJR) == 0) {
        return false;
    }
    library_lock();
    char path[ADHAN_LIBRARY_PATH_MAX];
    bool result = path_for(name, path, sizeof(path)) && file_size(path, NULL) &&
        strcmp(name, current_name) != 0 && remove(path) == 0;
    if (result) {
        if (strcmp(selected_fajr, name) == 0) strlcpy(selected_fajr, ADHAN_LIBRARY_BUILTIN, sizeof(selected_fajr));
        if (strcmp(selected_others, name) == 0) strlcpy(selected_others, ADHAN_LIBRARY_BUILTIN, sizeof(selected_others));
        if (strcmp(last_random, name) == 0) last_random[0] = '\0';
        const int index = excluded_index(name);
        if (index >= 0) {
            memmove(excluded[index], excluded[index + 1],
                (size_t)(excluded_count - index - 1) * ADHAN_LIBRARY_NAME_MAX);
            excluded_count--;
        }
        save_config();
    }
    library_unlock();
    return result;
}

bool adhan_library_choose(
        int prayer_index, unsigned random_value, char *name, size_t name_size) {
    library_lock();
    char fajr[ADHAN_LIBRARY_NAME_MAX];
    char others[ADHAN_LIBRARY_NAME_MAX];
    adhan_library_get_selection(fajr, others);
    const int count = adhan_library_list(scratch, ADHAN_LIBRARY_MAX_FILES + 1);
    bool result = count > 0;
    if (!result) {
        name[0] = '\0';
    } else if (prayer_index == ADHAN_LIBRARY_PRAYER_FAJR) {
        strlcpy(name, adhan_library_exists(fajr) ? fajr : scratch[0].name, name_size);
    } else if (strcmp(others, ADHAN_LIBRARY_RANDOM) != 0) {
        strlcpy(name, adhan_library_exists(others) ? others : scratch[0].name, name_size);
    } else {
        /* Pool: ticked recordings that are not Fajr recordings, compacted
         * to the front. Fajr recordings are never chosen here. */
        int pool = 0;
        for (int index = 0; index < count; index++) {
            if (scratch[index].rotation && !scratch[index].fajr_only) {
                if (index != pool) {
                    const adhan_library_entry_t swap = scratch[pool];
                    scratch[pool] = scratch[index];
                    scratch[index] = swap;
                }
                pool++;
            }
        }
        if (pool == 0) {
            /* Nothing eligible: the regular built-in adhan, else any
             * recording that is not a Fajr recording. */
            int fallback = -1;
            for (int index = 0; index < count && fallback < 0; index++) {
                if (scratch[index].builtin) fallback = index;
            }
            for (int index = 0; index < count && fallback < 0; index++) {
                if (!scratch[index].fajr_only) fallback = index;
            }
            if (fallback < 0) fallback = 0;
            if (fallback != 0) scratch[0] = scratch[fallback];
            pool = 1;
        }
        int candidates = pool;
        if (pool > 1) {
            for (int index = 0; index < pool; index++) {
                if (strcmp(scratch[index].name, last_random) == 0) {
                    scratch[index] = scratch[pool - 1];
                    candidates = pool - 1;
                    break;
                }
            }
        }
        strlcpy(name, scratch[random_value % (unsigned)candidates].name, name_size);
        strlcpy(last_random, name, sizeof(last_random));
        save_config();
    }
    library_unlock();
    return result;
}

bool adhan_library_prepare(const char *name) {
    library_lock();
    const bool result = adhan_library_exists(name);
    strlcpy(current_name, result ? name : ADHAN_LIBRARY_BUILTIN, sizeof(current_name));
    library_unlock();
    return result;
}

bool adhan_library_prepare_for_prayer(int prayer_index, unsigned random_value) {
    char name[ADHAN_LIBRARY_NAME_MAX];
    library_lock();
    const bool result = adhan_library_choose(prayer_index, random_value, name, sizeof(name)) &&
        adhan_library_prepare(name);
    if (!result) strlcpy(current_name, ADHAN_LIBRARY_BUILTIN, sizeof(current_name));
    library_unlock();
    return result;
}

void adhan_library_current_name(char *name, size_t size) {
    library_lock();
    strlcpy(name, current_name, size);
    library_unlock();
}

void adhan_library_current_path(char *path, size_t size) {
    library_lock();
    if (!path_for(current_name, path, size) || !file_size(path, NULL)) {
        strlcpy(path, builtin_path, size);
    }
    library_unlock();
}
