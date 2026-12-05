#include "firmware_update.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/task.h"

#include "download_lock.h"
#include "resumable_http.h"

#define OTA_VERSION_URL "https://drhammadkhan.github.io/Adhancron/firmware/version.txt"
#define OTA_IMAGE_URL "https://drhammadkhan.github.io/Adhancron/firmware/adhan-clock-esp32-s3-ota.bin"
#define OTA_INITIAL_DELAY_MS (2 * 60 * 1000)
#define OTA_REGULAR_DELAY_MS (6 * 60 * 60 * 1000)
#define OTA_RETRY_DELAY_MS (15 * 60 * 1000)

static const char *TAG = "adhan_ota";
static const adhan_settings_t *current_settings;
static const bool *station_connected;
static SemaphoreHandle_t playback_lock;
static SemaphoreHandle_t status_lock;
static TaskHandle_t update_task_handle;
static firmware_update_window_cb_t safe_window;
static firmware_update_status_t update_status;
static bool check_queued;

typedef struct {
    char value[32];
    size_t length;
} version_response_t;

static void set_status(bool running, const char *format, ...) {
    if (status_lock == NULL || xSemaphoreTake(status_lock, pdMS_TO_TICKS(250)) != pdTRUE) {
        return;
    }
    update_status.running = running;
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(update_status.message, sizeof(update_status.message), format, arguments);
    va_end(arguments);
    xSemaphoreGive(status_lock);
}

static esp_err_t version_event_handler(esp_http_client_event_t *event) {
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0 || event->user_data == NULL) {
        return ESP_OK;
    }
    version_response_t *response = event->user_data;
    const size_t remaining = sizeof(response->value) - 1 - response->length;
    const size_t count = (size_t)event->data_len < remaining
        ? (size_t)event->data_len : remaining;
    if (count > 0) {
        memcpy(response->value + response->length, event->data, count);
        response->length += count;
        response->value[response->length] = '\0';
    }
    return ESP_OK;
}

static bool fetch_latest_version(char version[32]) {
    version_response_t response = {0};
    const esp_http_client_config_t config = {
        .url = OTA_VERSION_URL,
        .event_handler = version_event_handler,
        .user_data = &response,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .buffer_size = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return false;
    }
    esp_http_client_set_header(client, "Cache-Control", "no-cache");
    const esp_err_t result = esp_http_client_perform(client);
    const int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (result != ESP_OK || status_code != 200 || response.length == 0) {
        ESP_LOGW(TAG, "Version check failed (%s, HTTP %d)",
            esp_err_to_name(result), status_code);
        return false;
    }

    size_t start = 0;
    while (start < response.length &&
            (response.value[start] == ' ' || response.value[start] == '\r' ||
             response.value[start] == '\n' || response.value[start] == '\t')) {
        start++;
    }
    size_t end = response.length;
    while (end > start &&
            (response.value[end - 1] == ' ' || response.value[end - 1] == '\r' ||
             response.value[end - 1] == '\n' || response.value[end - 1] == '\t')) {
        end--;
    }
    const size_t length = end - start;
    if (length == 0 || length >= 32) {
        return false;
    }
    memcpy(version, response.value + start, length);
    version[length] = '\0';
    return true;
}

typedef struct {
    const esp_partition_t *partition;
    esp_ota_handle_t handle;
    bool begun;
} ota_download_t;

static bool ota_accept_size(void *context, int64_t total, char *error, size_t error_size) {
    ota_download_t *download = context;
    if (total > (int64_t)download->partition->size) {
        strlcpy(error, "the image is larger than the update partition", error_size);
        return false;
    }
    if (esp_ota_begin(download->partition, OTA_WITH_SEQUENTIAL_WRITES, &download->handle) != ESP_OK) {
        strlcpy(error, "could not prepare the update partition", error_size);
        return false;
    }
    download->begun = true;
    return true;
}

static esp_err_t ota_write(void *context, const uint8_t *data, size_t length) {
    ota_download_t *download = context;
    return download->begun ? esp_ota_write(download->handle, data, length) : ESP_FAIL;
}

static esp_err_t ota_restart(void *context) {
    ota_download_t *download = context;
    if (download->begun) {
        esp_ota_abort(download->handle);
        download->begun = false;
    }
    if (esp_ota_begin(download->partition, OTA_WITH_SEQUENTIAL_WRITES, &download->handle) != ESP_OK) {
        return ESP_FAIL;
    }
    download->begun = true;
    return ESP_OK;
}

/* Downloads the image into the spare OTA partition, resuming after stalls
 * and dropped connections, then validates it and selects it for boot. */
static esp_err_t download_and_install(const char *image_url, char *error, size_t error_size) {
    ota_download_t download = {.partition = esp_ota_get_next_update_partition(NULL)};
    if (download.partition == NULL) {
        strlcpy(error, "no update partition", error_size);
        return ESP_FAIL;
    }
    const resumable_http_sink_t sink = {
        .accept_size = ota_accept_size,
        .write = ota_write,
        .restart = ota_restart,
        .context = &download,
    };
    int64_t received = 0;
    if (!resumable_http_get(image_url, download.partition->size, &sink,
            &received, error, error_size)) {
        if (download.begun) esp_ota_abort(download.handle);
        return ESP_FAIL;
    }
    /* esp_ota_end verifies the image (chip, segments and checksum/hash). */
    esp_err_t result = esp_ota_end(download.handle);
    if (result != ESP_OK) {
        snprintf(error, error_size, "the downloaded image is invalid (%s)", esp_err_to_name(result));
        return result;
    }
    result = esp_ota_set_boot_partition(download.partition);
    if (result != ESP_OK) {
        snprintf(error, error_size, "could not select the new image (%s)", esp_err_to_name(result));
    }
    return result;
}

static bool install_update(const char *version) {
    if (safe_window != NULL && !safe_window()) {
        set_status(false, "Version %s is ready; installation is postponed around adhan time", version);
        return false;
    }
    /* Let a Fajr adhan or default adhan download finish first (before
     * taking the playback lock, so an adhan is never held up). */
    set_status(true, "Version %s is ready; waiting for another download to finish", version);
    if (!download_lock_take(3 * 60 * 1000)) {
        set_status(false, "Version %s is ready; waiting for another download to finish", version);
        return false;
    }
    if (xSemaphoreTake(playback_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        download_lock_give();
        set_status(false, "Version %s is ready; installation is waiting for playback to finish", version);
        return false;
    }
    set_status(true, "Installing version %s", version);
    char image_url[192];
    const int image_url_length = snprintf(
        image_url, sizeof(image_url), "%s?v=%s", OTA_IMAGE_URL, version);
    if (image_url_length < 0 || (size_t)image_url_length >= sizeof(image_url)) {
        download_lock_give();
        xSemaphoreGive(playback_lock);
        set_status(false, "Update URL is invalid");
        return false;
    }
    ESP_LOGI(TAG, "Installing firmware %s from %s", version, image_url);
    char error[72] = "the download failed";
    const esp_err_t result = download_and_install(image_url, error, sizeof(error));
    download_lock_give();
    xSemaphoreGive(playback_lock);
    if (result != ESP_OK) {
        /* Free internal RAM helps tell memory pressure from network trouble. */
        const unsigned internal_kb = (unsigned)(heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
        ESP_LOGE(TAG, "Firmware installation failed: %s (largest internal block %u KB)",
            error, internal_kb);
        set_status(false, "Update failed: %s (RAM %u KB); will retry", error, internal_kb);
        return false;
    }

    set_status(false, "Version %s installed; restarting", version);
    ESP_LOGI(TAG, "Firmware %s installed; restarting", version);
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
    return true;
}

static bool check_for_update(void) {
    char latest_version[32] = {0};
    const char *installed_version = esp_app_get_description()->version;
    set_status(true, "Checking for updates");
    if (!fetch_latest_version(latest_version)) {
        set_status(false, "Could not reach the update service; will retry later");
        return false;
    }
    if (status_lock != NULL && xSemaphoreTake(status_lock, pdMS_TO_TICKS(250)) == pdTRUE) {
        strlcpy(update_status.available_version, latest_version,
            sizeof(update_status.available_version));
        xSemaphoreGive(status_lock);
    }
    if (strcmp(latest_version, installed_version) == 0) {
        set_status(false, "Firmware is up to date");
        return true;
    }
    return install_update(latest_version);
}

static void update_manager_task(void *unused) {
    TickType_t wait_time = pdMS_TO_TICKS(OTA_INITIAL_DELAY_MS);
    while (true) {
        const bool manual = ulTaskNotifyTake(pdTRUE, wait_time) > 0;
        if (status_lock != NULL && xSemaphoreTake(status_lock, pdMS_TO_TICKS(250)) == pdTRUE) {
            check_queued = false;
            xSemaphoreGive(status_lock);
        }
        if (!manual && !current_settings->automatic_updates) {
            set_status(false, "Automatic updates are off");
            wait_time = pdMS_TO_TICKS(OTA_REGULAR_DELAY_MS);
            continue;
        }
        if (station_connected == NULL || !*station_connected) {
            set_status(false, "Waiting for an internet connection");
            wait_time = pdMS_TO_TICKS(OTA_RETRY_DELAY_MS);
            continue;
        }
        if (!manual && !current_settings->location_configured) {
            set_status(false, "Automatic updates start after setup is complete");
            wait_time = pdMS_TO_TICKS(OTA_RETRY_DELAY_MS);
            continue;
        }
        const bool completed = check_for_update();
        wait_time = pdMS_TO_TICKS(completed ? OTA_REGULAR_DELAY_MS : OTA_RETRY_DELAY_MS);
    }
}

void firmware_update_start(
        const adhan_settings_t *settings,
        const bool *wifi_connected,
        SemaphoreHandle_t playback_mutex,
        firmware_update_window_cb_t window_is_safe) {
    current_settings = settings;
    station_connected = wifi_connected;
    playback_lock = playback_mutex;
    safe_window = window_is_safe;
    status_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(status_lock == NULL ? ESP_ERR_NO_MEM : ESP_OK);
    strlcpy(update_status.current_version, esp_app_get_description()->version,
        sizeof(update_status.current_version));
    strlcpy(update_status.message, "Update check scheduled", sizeof(update_status.message));

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK &&
            state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
        ESP_LOGI(TAG, "Confirmed firmware %s after successful startup",
            update_status.current_version);
    }

    ESP_ERROR_CHECK(xTaskCreate(
        update_manager_task, "firmware_update", 12288, NULL, 2,
        &update_task_handle) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

bool firmware_update_request_check(void) {
    if (update_task_handle == NULL || status_lock == NULL) {
        return false;
    }
    if (xSemaphoreTake(status_lock, pdMS_TO_TICKS(250)) != pdTRUE) {
        return false;
    }
    if (update_status.running || check_queued) {
        xSemaphoreGive(status_lock);
        return false;
    }
    check_queued = true;
    strlcpy(update_status.message, "Update check queued", sizeof(update_status.message));
    xSemaphoreGive(status_lock);
    xTaskNotifyGive(update_task_handle);
    return true;
}

void firmware_update_get_status(firmware_update_status_t *status) {
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof(*status));
    if (status_lock != NULL && xSemaphoreTake(status_lock, pdMS_TO_TICKS(250)) == pdTRUE) {
        *status = update_status;
        xSemaphoreGive(status_lock);
    }
}
