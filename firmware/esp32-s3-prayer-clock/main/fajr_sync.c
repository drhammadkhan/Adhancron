#include "fajr_sync.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#include "adhan_library.h"
#include "audio_storage.h"

#define FAJR_SYNC_URL "https://drhammadkhan.github.io/Adhancron/firmware/fajr-adhan.mp3"
#define FAJR_SYNC_SHA_URL FAJR_SYNC_URL ".sha256"
#define FAJR_SYNC_TEMP_PATH ADHAN_LIBRARY_DIR "/fajr.tmp"
#define FAJR_SYNC_MAX_BYTES (15 * 1024 * 1024)
#define FAJR_SYNC_CHUNK (16 * 1024)

static const char *TAG = "fajr_sync";

static const bool *sd_mounted;
static const bool *wifi_connected;
static fajr_sync_busy_t playback_busy;
static fajr_sync_status_t status = {.message = "Waiting for Wi-Fi and an SD card"};

void fajr_sync_get_status(fajr_sync_status_t *out) {
    *out = status;
}

static void set_status(const char *message, bool installed) {
    strlcpy(status.message, message, sizeof(status.message));
    status.installed = installed;
}

static void hex_digest(const uint8_t digest[32], char hex[65]) {
    for (int index = 0; index < 32; index++) {
        snprintf(hex + index * 2, 3, "%02x", digest[index]);
    }
}

/* SHA-256 of a file on the card, or false if it cannot be read. */
static bool file_sha256(const char *path, char hex[65]) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    uint8_t *buffer = malloc(FAJR_SYNC_CHUNK);
    if (buffer == NULL) {
        fclose(file);
        return false;
    }
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    bool ok = mbedtls_sha256_starts(&context, 0) == 0;
    size_t count;
    while (ok && (count = fread(buffer, 1, FAJR_SYNC_CHUNK, file)) > 0) {
        ok = mbedtls_sha256_update(&context, buffer, count) == 0;
    }
    ok = ok && !ferror(file);
    uint8_t digest[32];
    ok = ok && mbedtls_sha256_finish(&context, digest) == 0;
    mbedtls_sha256_free(&context);
    free(buffer);
    fclose(file);
    if (ok) hex_digest(digest, hex);
    return ok;
}

/* Reads "<64 hex digits>  fajr-adhan.mp3" as written by sha256sum. */
static bool fetch_published_sha256(char hex[65]) {
    const esp_http_client_config_t config = {
        .url = FAJR_SYNC_SHA_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) return false;
    esp_http_client_set_header(client, "Cache-Control", "no-cache");
    char body[160] = {0};
    bool ok = esp_http_client_open(client, 0) == ESP_OK;
    if (ok) {
        esp_http_client_fetch_headers(client);
        ok = esp_http_client_get_status_code(client) == 200;
    }
    int length = 0;
    while (ok && length < (int)sizeof(body) - 1) {
        const int read = esp_http_client_read(client, body + length, sizeof(body) - 1 - length);
        if (read < 0) ok = false;
        if (read <= 0) break;
        length += read;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (!ok || length < 64) return false;
    for (int index = 0; index < 64; index++) {
        if (!isxdigit((unsigned char)body[index])) return false;
        hex[index] = (char)tolower((unsigned char)body[index]);
    }
    hex[64] = '\0';
    return length == 64 || isspace((unsigned char)body[64]);
}

/* Downloads to a temporary file, checking size, free space and checksum. */
static bool download_verified(const char *expected_hex, char *error, size_t error_size) {
    const esp_http_client_config_t config = {
        .url = FAJR_SYNC_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .keep_alive_enable = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        strlcpy(error, "could not start the download", error_size);
        return false;
    }
    uint8_t *buffer = malloc(FAJR_SYNC_CHUNK);
    FILE *file = NULL;
    bool ok = false;
    int64_t written = 0;
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);

    if (buffer == NULL) {
        strlcpy(error, "not enough memory", error_size);
        goto cleanup;
    }
    if (esp_http_client_open(client, 0) != ESP_OK) {
        strlcpy(error, "could not reach GitHub Pages", error_size);
        goto cleanup;
    }
    const int64_t length = esp_http_client_fetch_headers(client);
    const int http_status = esp_http_client_get_status_code(client);
    if (http_status != 200 || length <= 0 || length > FAJR_SYNC_MAX_BYTES) {
        snprintf(error, error_size, "download refused (HTTP %d, %lld bytes)",
            http_status, (long long)length);
        goto close;
    }
    uint64_t free_bytes = 0;
    if (esp_vfs_fat_info(ADHAN_SD_BASE_PATH, NULL, &free_bytes) != ESP_OK ||
            (uint64_t)length + ADHAN_LIBRARY_SD_RESERVE_BYTES > free_bytes) {
        strlcpy(error, "not enough free space on the SD card", error_size);
        goto close;
    }
    mkdir(ADHAN_LIBRARY_DIR, 0775);
    remove(FAJR_SYNC_TEMP_PATH);
    file = fopen(FAJR_SYNC_TEMP_PATH, "wb");
    if (file == NULL || mbedtls_sha256_starts(&context, 0) != 0) {
        strlcpy(error, "could not write to the SD card", error_size);
        goto close;
    }
    while (written < length) {
        const int wanted = length - written > FAJR_SYNC_CHUNK
            ? FAJR_SYNC_CHUNK : (int)(length - written);
        const int read = esp_http_client_read(client, (char *)buffer, wanted);
        if (read <= 0) {
            strlcpy(error, "the download stopped early", error_size);
            goto close;
        }
        if (fwrite(buffer, 1, (size_t)read, file) != (size_t)read ||
                mbedtls_sha256_update(&context, buffer, (size_t)read) != 0) {
            strlcpy(error, "could not write to the SD card", error_size);
            goto close;
        }
        written += read;
    }
    uint8_t digest[32];
    char actual_hex[65];
    if (mbedtls_sha256_finish(&context, digest) != 0) goto close;
    hex_digest(digest, actual_hex);
    if (strcmp(actual_hex, expected_hex) != 0) {
        strlcpy(error, "the download did not match its checksum", error_size);
        goto close;
    }
    ok = true;

close:
    esp_http_client_close(client);
cleanup:
    mbedtls_sha256_free(&context);
    if (file != NULL && fclose(file) != 0) {
        strlcpy(error, "could not finish writing to the SD card", error_size);
        ok = false;
    }
    if (!ok) remove(FAJR_SYNC_TEMP_PATH);
    free(buffer);
    esp_http_client_cleanup(client);
    return ok;
}

/* Returns the delay before the next check, in minutes. */
static int sync_once(void) {
    if (!*sd_mounted) {
        set_status("Insert a microSD card to receive the Fajr adhan", false);
        return 5;
    }
    char path[ADHAN_LIBRARY_PATH_MAX];
    adhan_library_entry_path(ADHAN_LIBRARY_SYNCED_FAJR, path, sizeof(path));
    const bool installed = adhan_library_exists(ADHAN_LIBRARY_SYNCED_FAJR);
    if (!*wifi_connected) {
        set_status(installed ? "Fajr adhan on the SD card; waiting for Wi-Fi to check for updates"
            : "Waiting for Wi-Fi to download the Fajr adhan", installed);
        return 5;
    }
    if (playback_busy()) return 5;

    char published[65];
    if (!fetch_published_sha256(published)) {
        set_status(installed ? "Fajr adhan on the SD card; update check failed"
            : "Could not check for the Fajr adhan; retrying", installed);
        return 30;
    }
    char local[65];
    if (installed && file_sha256(path, local) && strcmp(local, published) == 0) {
        set_status("Fajr adhan on the SD card is up to date", true);
        return 24 * 60;
    }

    ESP_LOGI(TAG, "%s the Fajr adhan from GitHub Pages",
        installed ? "Updating" : "Downloading");
    char error[64] = "the download failed";
    if (!download_verified(published, error, sizeof(error))) {
        char message[sizeof(status.message)];
        snprintf(message, sizeof(message), "Fajr download failed: %.60s", error);
        ESP_LOGW(TAG, "%s", message);
        set_status(message, installed);
        return 30;
    }
    if (playback_busy()) {
        /* An adhan started meanwhile; install on the next pass. */
        remove(FAJR_SYNC_TEMP_PATH);
        return 5;
    }
    remove(path);
    if (rename(FAJR_SYNC_TEMP_PATH, path) != 0) {
        remove(FAJR_SYNC_TEMP_PATH);
        set_status("Could not install the Fajr adhan on the SD card", false);
        return 30;
    }
    adhan_library_synced_fajr_installed(!installed);
    ESP_LOGI(TAG, "Fajr adhan %s on the SD card", installed ? "updated" : "installed");
    set_status(installed ? "Fajr adhan updated from GitHub" : "Fajr adhan downloaded from GitHub", true);
    return 24 * 60;
}

static void fajr_sync_task(void *unused) {
    (void)unused;
    vTaskDelay(pdMS_TO_TICKS(60 * 1000));
    while (true) {
        const int minutes = sync_once();
        vTaskDelay(pdMS_TO_TICKS((uint32_t)minutes * 60 * 1000));
    }
}

void fajr_sync_start(
        const bool *sd_is_mounted, const bool *wifi_is_connected, fajr_sync_busy_t busy) {
    sd_mounted = sd_is_mounted;
    wifi_connected = wifi_is_connected;
    playback_busy = busy;
    if (xTaskCreate(fajr_sync_task, "fajr_sync", 6144, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start the Fajr adhan sync");
    }
}
