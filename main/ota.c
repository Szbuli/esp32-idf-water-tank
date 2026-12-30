#include "ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"

#include "credentials.h"
#include "mqtt.h"
#include "mqtt_topics.h"
#include "pump.h"
#include "remote_log.h"

#ifndef OTA_TOKEN
#error "Define OTA_TOKEN in include/credentials.h, see README.md"
#endif

#define BUFFER_SIZE 4096
#define MAX_RECEIVE_TIMEOUTS 3

// a new firmware is kept after it ran this long and connected to MQTT
#define CONFIRM_AFTER_S 60
// otherwise the previous one is restored
#define ROLLBACK_AFTER_S (5 * 60)

static const char* TAG = "ota";

static volatile bool mqttConnected = false;

static bool isPendingVerify() {
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK
        && state == ESP_OTA_IMG_PENDING_VERIFY;
}

static void verifyNewFirmware(void* arg) {
    for (int seconds = 0; seconds < ROLLBACK_AFTER_S; seconds++) {
        if (seconds >= CONFIRM_AFTER_S && mqttConnected) {
            ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
            ESP_LOGI(TAG, "new firmware confirmed");
            vTaskDelete(NULL);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    ESP_LOGE(TAG, "new firmware could not connect to MQTT, restoring the previous one");
    esp_ota_mark_app_invalid_rollback_and_reboot();
    vTaskDelete(NULL);
}

void ota_init() {
    if (isPendingVerify()) {
        ESP_LOGW(TAG, "first start of a new firmware, waiting for confirmation");
        xTaskCreate(verifyNewFirmware, "ota-verify", 4096, NULL, 2, NULL);
    }
}

void ota_set_mqtt_connected(bool connected) {
    mqttConnected = connected;
}

static esp_err_t sendError(httpd_req_t* req, httpd_err_code_t code, const char* message) {
    ESP_LOGW(TAG, "request rejected: %s", message);
    httpd_resp_send_err(req, code, message);
    // closes the connection, so the rest of the upload is not read
    return ESP_FAIL;
}

static bool isAuthorized(httpd_req_t* req) {
    static const char expected[] = "Bearer " OTA_TOKEN;
    char actual[sizeof(expected)] = { 0 };

    if (httpd_req_get_hdr_value_len(req, "Authorization") != sizeof(expected) - 1
        || httpd_req_get_hdr_value_str(req, "Authorization", actual, sizeof(actual)) != ESP_OK) {
        return false;
    }

    // constant time, so the response time does not reveal how much of the token matches
    unsigned char difference = 0;
    for (size_t i = 0; i < sizeof(expected); i++) {
        difference |= expected[i] ^ actual[i];
    }
    return difference == 0;
}

static esp_err_t statusHandler(httpd_req_t* req) {
    if (!isAuthorized(req)) {
        return sendError(req, HTTPD_401_UNAUTHORIZED, "invalid token");
    }

    char json[256];
    snprintf(json, sizeof(json),
        "{\"version\":\"%s\",\"sha256\":\"%s\",\"partition\":\"%s\",\"confirmed\":%s,\"mqtt\":%s,\"reset_reason\":%d,\"uptime\":%lu}\n",
        esp_app_get_description()->version, esp_app_get_elf_sha256_str(), esp_ota_get_running_partition()->label,
        isPendingVerify() ? "false" : "true", mqttConnected ? "true" : "false", (int)esp_reset_reason(),
        (unsigned long)(xTaskGetTickCount() / configTICK_RATE_HZ));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t logHandler(httpd_req_t* req) {
    if (!isAuthorized(req)) {
        return sendError(req, HTTPD_401_UNAUTHORIZED, "invalid token");
    }

    uint32_t from = 0;
    char query[32];
    char value[16];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK
        && httpd_query_key_value(query, "from", value, sizeof(value)) == ESP_OK) {
        from = strtoul(value, NULL, 10);
    }

    char* log = malloc(REMOTE_LOG_SIZE);
    if (log == NULL) {
        return sendError(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    uint32_t next;
    size_t length = remote_log_read(from, log, &next);

    char nextStr[16];
    snprintf(nextStr, sizeof(nextStr), "%lu", (unsigned long)next);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "X-Log-Next", nextStr);
    esp_err_t err = httpd_resp_send(req, log, length);
    free(log);
    return err;
}

static esp_err_t receiveImage(httpd_req_t* req, esp_ota_handle_t handle) {
    char* buffer = malloc(BUFFER_SIZE);
    if (buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_OK;
    size_t remaining = req->content_len;
    int timeouts = 0;

    while (remaining > 0 && err == ESP_OK) {
        int received = httpd_req_recv(req, buffer, remaining < BUFFER_SIZE ? remaining : BUFFER_SIZE);
        if (received == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < MAX_RECEIVE_TIMEOUTS) {
            continue;
        }
        if (received <= 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        timeouts = 0;
        remaining -= received;
        err = esp_ota_write(handle, buffer, received);
    }

    free(buffer);
    return err;
}

static bool isSameProject(const esp_partition_t* partition) {
    esp_app_desc_t description;
    return esp_ota_get_partition_description(partition, &description) == ESP_OK
        && strcmp(description.project_name, esp_app_get_description()->project_name) == 0;
}

static void restart() {
    turnOffRelay1();
    turnOffRelay2();
    if (mqtt_client != NULL) {
        esp_mqtt_client_enqueue(mqtt_client, MQTT_PUMP_TOPIC, OFF_PAYLOAD, 0, 0, 0, true);
        esp_mqtt_client_enqueue(mqtt_client, MQTT_OVERFLOW_PUMP_TOPIC, OFF_PAYLOAD, 0, 0, 0, true);
    }
    // let the response and the MQTT messages out
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static esp_err_t updateHandler(httpd_req_t* req) {
    if (!isAuthorized(req)) {
        return sendError(req, HTTPD_401_UNAUTHORIZED, "invalid token");
    }

    const esp_partition_t* partition = esp_ota_get_next_update_partition(NULL);
    if (partition == NULL) {
        return sendError(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no OTA partition");
    }
    if (req->content_len == 0) {
        return sendError(req, HTTPD_400_BAD_REQUEST, "empty image");
    }
    if (req->content_len > partition->size) {
        return sendError(req, HTTPD_413_CONTENT_TOO_LARGE, "image does not fit in the partition");
    }

    ESP_LOGI(TAG, "receiving %u bytes to %s", (unsigned)req->content_len, partition->label);

    esp_ota_handle_t handle;
    esp_err_t err = esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
        return sendError(req, HTTPD_403_FORBIDDEN, "the running firmware is not confirmed yet, try again later");
    }
    if (err != ESP_OK) {
        return sendError(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }

    err = receiveImage(req, handle);
    if (err != ESP_OK) {
        esp_ota_abort(handle);
        return sendError(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }

    // checks the hash of the image
    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        return sendError(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(err));
    }
    if (!isSameProject(partition)) {
        return sendError(req, HTTPD_400_BAD_REQUEST, "image belongs to another project");
    }

    err = esp_ota_set_boot_partition(partition);
    if (err != ESP_OK) {
        return sendError(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "update written, restarting");
    httpd_resp_sendstr(req, "OK, restarting\n");
    restart();
    return ESP_OK;
}

void ota_start_server() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    // leave sockets for MQTT
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 10;

    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &config));

    const httpd_uri_t handlers[] = {
        { .uri = "/status", .method = HTTP_GET, .handler = statusHandler },
        { .uri = "/log", .method = HTTP_GET, .handler = logHandler },
        { .uri = "/ota", .method = HTTP_POST, .handler = updateHandler },
    };
    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &handlers[i]));
    }

    ESP_LOGI(TAG, "server started, version %s on %s", esp_app_get_description()->version, esp_ota_get_running_partition()->label);
}
