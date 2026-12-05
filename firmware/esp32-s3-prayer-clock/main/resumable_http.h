#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * HTTPS download that survives stalls and dropped connections.
 *
 * Empty reads and read timeouts are waited out for up to a minute; a
 * dropped connection is resumed from the bytes already received with a
 * Range request (up to six attempts). If the server ignores the range, the
 * caller's restart callback discards what was received and the download
 * starts again from the beginning.
 */

typedef struct {
    /* Called once with the total size before any data. Return false (and
     * fill error) to refuse, for example when there is not enough space. */
    bool (*accept_size)(void *context, int64_t total, char *error, size_t error_size);
    /* Receives the body in order. */
    esp_err_t (*write)(void *context, const uint8_t *data, size_t length);
    /* Discard everything written so far (server ignored the Range). */
    esp_err_t (*restart)(void *context);
    /* Optional: return true to stop between attempts (e.g. adhan playing). */
    bool (*should_stop)(void *context);
    void *context;
} resumable_http_sink_t;

/* Returns true when the whole body was delivered to the sink. */
bool resumable_http_get(
    const char *url, int64_t max_bytes, const resumable_http_sink_t *sink,
    int64_t *received, char *error, size_t error_size);
