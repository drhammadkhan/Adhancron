#include "resumable_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RESUMABLE_CHUNK (16 * 1024)
#define RESUMABLE_ATTEMPTS 6
#define RESUMABLE_STALL_LIMIT 6 /* x 10 s read timeout */

static const char *TAG = "resumable_http";

typedef enum { PART_COMPLETE, PART_RETRY, PART_FATAL } part_result_t;

/* One request for bytes [*received, total). */
static part_result_t download_part(
        const char *url, int64_t max_bytes, const resumable_http_sink_t *sink,
        uint8_t *buffer, int64_t *received, int64_t *total,
        char *error, size_t error_size) {
    const esp_http_client_config_t config = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        strlcpy(error, "could not start the download", error_size);
        return PART_RETRY;
    }
    char range[48];
    if (*received > 0) {
        snprintf(range, sizeof(range), "bytes=%lld-", (long long)*received);
        esp_http_client_set_header(client, "Range", range);
    }
    part_result_t result = PART_RETRY;
    if (esp_http_client_open(client, 0) != ESP_OK) {
        strlcpy(error, "could not reach the server", error_size);
        esp_http_client_cleanup(client);
        return PART_RETRY;
    }
    const int64_t length = esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (*received > 0 && status == 200) {
        /* The server ignored the range: start again. */
        if (sink->restart(sink->context) != ESP_OK) {
            strlcpy(error, "could not restart the download", error_size);
            result = PART_FATAL;
            goto done;
        }
        *received = 0;
    }
    const bool resumed = *received > 0 && status == 206;
    if ((status != 200 && !resumed) || length <= 0) {
        snprintf(error, error_size, "download refused (HTTP %d)", status);
        result = status >= 400 && status < 500 ? PART_FATAL : PART_RETRY;
        goto done;
    }
    if (*total == 0) {
        *total = *received + length;
        if (*total > max_bytes) {
            strlcpy(error, "the file is larger than expected", error_size);
            result = PART_FATAL;
            goto done;
        }
        if (sink->accept_size != NULL &&
                !sink->accept_size(sink->context, *total, error, error_size)) {
            result = PART_FATAL;
            goto done;
        }
    } else if (*received + length != *total) {
        strlcpy(error, "the file changed during the download", error_size);
        result = PART_FATAL;
        goto done;
    }

    int stalls = 0;
    while (*received < *total) {
        const int64_t remaining = *total - *received;
        const int wanted = remaining > RESUMABLE_CHUNK ? RESUMABLE_CHUNK : (int)remaining;
        const int read = esp_http_client_read(client, (char *)buffer, wanted);
        if (read == -ESP_ERR_HTTP_EAGAIN || read == 0) {
            /* A read timed out or a TLS record carried no body yet. */
            if (esp_http_client_is_complete_data_received(client) ||
                    ++stalls > RESUMABLE_STALL_LIMIT) {
                snprintf(error, error_size, "stalled after %lld of %lld KB",
                    (long long)(*received / 1024), (long long)(*total / 1024));
                goto done;
            }
            continue;
        }
        if (read < 0) {
            snprintf(error, error_size, "connection lost after %lld of %lld KB",
                (long long)(*received / 1024), (long long)(*total / 1024));
            goto done;
        }
        stalls = 0;
        if (sink->write(sink->context, buffer, (size_t)read) != ESP_OK) {
            strlcpy(error, "could not store the download", error_size);
            result = PART_FATAL;
            goto done;
        }
        *received += read;
    }
    result = PART_COMPLETE;

done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

bool resumable_http_get(
        const char *url, int64_t max_bytes, const resumable_http_sink_t *sink,
        int64_t *received_out, char *error, size_t error_size) {
    /* The buffer lives in PSRAM, leaving internal RAM for TLS and Wi-Fi. */
    uint8_t *buffer = heap_caps_malloc(RESUMABLE_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer == NULL) buffer = malloc(RESUMABLE_CHUNK);
    if (buffer == NULL) {
        strlcpy(error, "not enough memory", error_size);
        return false;
    }
    /* Keep the radio awake so a long download is not slowed or dropped. */
    wifi_ps_type_t previous_power_save = WIFI_PS_MIN_MODEM;
    esp_wifi_get_ps(&previous_power_save);
    esp_wifi_set_ps(WIFI_PS_NONE);

    int64_t received = 0;
    int64_t total = 0;
    part_result_t result = PART_RETRY;
    for (int attempt = 0; attempt < RESUMABLE_ATTEMPTS && result == PART_RETRY; attempt++) {
        if (attempt > 0) {
            if (sink->should_stop != NULL && sink->should_stop(sink->context)) {
                strlcpy(error, "paused for adhan playback", error_size);
                break;
            }
            ESP_LOGW(TAG, "Resuming %s at %lld bytes (%s)", url, (long long)received, error);
            vTaskDelay(pdMS_TO_TICKS(2000 * attempt));
        }
        result = download_part(url, max_bytes, sink, buffer, &received, &total, error, error_size);
    }

    esp_wifi_set_ps(previous_power_save);
    free(buffer);
    if (received_out != NULL) *received_out = received;
    return result == PART_COMPLETE;
}
