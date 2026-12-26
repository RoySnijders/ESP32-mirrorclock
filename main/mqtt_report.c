#include "mqtt_report.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "mqtt_client.h"
#include "sdkconfig.h"

static const char *TAG = "mqtt_report";
#define MQTT_CONNECTED BIT0
#define MQTT_PUBLISHED BIT1
#define MQTT_FAILED BIT2

static void mqtt_event(void *arg, esp_event_base_t base, int32_t event_id, void *data)
{
    (void)base;
    EventGroupHandle_t events = arg;
    const esp_mqtt_event_t *event = data;
    switch (event_id) {
    case MQTT_EVENT_CONNECTED:
        xEventGroupSetBits(events, MQTT_CONNECTED);
        break;
    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "Broker acknowledged MQTT message id=%d", event->msg_id);
        xEventGroupSetBits(events, MQTT_PUBLISHED);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT disconnected");
        xEventGroupSetBits(events, MQTT_FAILED);
        break;
    case MQTT_EVENT_ERROR:
        if (event->error_handle) {
            ESP_LOGW(TAG, "MQTT error type=%d socket_errno=%d",
                     event->error_handle->error_type,
                     event->error_handle->esp_transport_sock_errno);
        } else {
            ESP_LOGW(TAG, "MQTT error");
        }
        xEventGroupSetBits(events, MQTT_FAILED);
        break;
    default:
        break;
    }
}

static TickType_t remaining_ticks(int64_t deadline_us)
{
    int64_t ms = (deadline_us - esp_timer_get_time()) / 1000;
    if (ms <= 0) {
        return 0;
    }
    TickType_t ticks = pdMS_TO_TICKS((uint32_t)ms);
    return ticks ? ticks : 1;
}

static bool publish_one(esp_mqtt_client_handle_t client, EventGroupHandle_t events,
                        const char *topic, const char *payload, int retain,
                        int64_t deadline_us)
{
    if (!remaining_ticks(deadline_us)) {
        ESP_LOGW(TAG, "No wake budget left to publish %s", topic);
        return false;
    }
    int id = esp_mqtt_client_publish(client, topic, payload, strlen(payload), 1, retain);
    if (id < 0) {
        ESP_LOGW(TAG, "MQTT publish to %s failed: %d", topic, id);
        return false;
    }
    ESP_LOGI(TAG, "Publishing to %s, id=%d payload=%s", topic, id, payload);
    EventBits_t bits = xEventGroupWaitBits(events, MQTT_PUBLISHED | MQTT_FAILED,
                                           pdTRUE, pdFALSE, remaining_ticks(deadline_us));
    if ((bits & MQTT_FAILED) || !(bits & MQTT_PUBLISHED)) {
        ESP_LOGW(TAG, "MQTT publish to %s failed or timed out", topic);
        return false;
    }
    return true;
}

static bool clock_payload(time_t sync_epoch, char *payload, size_t capacity)
{
    struct tm utc;
    char timestamp[32];
    if (!gmtime_r(&sync_epoch, &utc) ||
        !strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc)) {
        ESP_LOGW(TAG, "Could not format clock update time");
        return false;
    }
    int length = snprintf(payload, capacity,
                          "{\"status\":\"write_acknowledged\",\"timestamp\":\"%s\","
                          "\"epoch\":%" PRId64 "}", timestamp, (int64_t)sync_epoch);
    if (length < 0 || (size_t)length >= capacity) {
        ESP_LOGW(TAG, "Clock update message is too long");
        return false;
    }
    return true;
}

bool mqtt_publish_report(const mqtt_report_t *report, int64_t deadline_us)
{
    const char *topic = CONFIG_MIRROR_MQTT_TOPIC;
    if (!report || !CONFIG_MIRROR_MQTT_BROKER_URI[0] ||
        (report->ble_rssi_count && !report->ble_rssi_dbm) ||
        (report->clock_updated && (!topic[0] || strchr(topic, '+') || strchr(topic, '#')))) {
        ESP_LOGW(TAG, "Invalid MQTT report, broker URI or publish topic");
        return false;
    }
    if (!remaining_ticks(deadline_us)) {
        ESP_LOGW(TAG, "No wake budget left for MQTT");
        return false;
    }
    EventGroupHandle_t events = xEventGroupCreate();
    if (!events) {
        ESP_LOGW(TAG, "Could not allocate MQTT event group");
        return false;
    }
    const esp_mqtt_client_config_t config = {
        .broker.address.uri = CONFIG_MIRROR_MQTT_BROKER_URI,
        .network.timeout_ms = 3000,
        .network.disable_auto_reconnect = true,
    };
    esp_mqtt_client_handle_t client = esp_mqtt_client_init(&config);
    if (!client) {
        ESP_LOGW(TAG, "Could not initialize MQTT client");
        vEventGroupDelete(events);
        return false;
    }
    bool started = false, delivered = false;
    esp_err_t err = esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event, events);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT event registration failed: %s", esp_err_to_name(err));
        goto cleanup;
    }
    err = esp_mqtt_client_start(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT start failed: %s", esp_err_to_name(err));
        goto cleanup;
    }
    started = true;
    EventBits_t bits = xEventGroupWaitBits(events, MQTT_CONNECTED | MQTT_FAILED,
                                           pdFALSE, pdFALSE, remaining_ticks(deadline_us));
    if (!(bits & MQTT_CONNECTED) || (bits & MQTT_FAILED)) {
        ESP_LOGW(TAG, "MQTT connection failed or timed out");
        goto cleanup;
    }

    char payload[128];
    if (report->clock_updated) {
        if (!clock_payload(report->sync_epoch, payload, sizeof(payload)) ||
            !publish_one(client, events, topic, payload, 0, deadline_us)) {
            goto cleanup;
        }
    }
    if (report->wifi_rssi_valid) {
        snprintf(payload, sizeof(payload), "%d", report->wifi_rssi_dbm);
        if (!publish_one(client, events, "mirrorclock/wifi_rssi", payload, 1, deadline_us)) {
            goto cleanup;
        }
    }
    for (size_t i = 0; i < report->ble_rssi_count; ++i) {
        snprintf(payload, sizeof(payload), "%d", report->ble_rssi_dbm[i]);
        if (!publish_one(client, events, "mirrorclock/ble_rssi", payload, 1, deadline_us)) {
            goto cleanup;
        }
    }
    if (report->temperature_valid) {
        int scaled = ((int)report->temperature_fahrenheit - 32) * 50;
        int tenths = (scaled + (scaled < 0 ? -4 : 4)) / 9;
        unsigned magnitude = tenths < 0 ? (unsigned)-tenths : (unsigned)tenths;
        snprintf(payload, sizeof(payload), "%s%u.%u",
                 tenths < 0 ? "-" : "", magnitude / 10, magnitude % 10);
        if (!publish_one(client, events, "mirrorclock/temperature", payload, 1, deadline_us)) {
            goto cleanup;
        }
    }
    delivered = true;

cleanup:
    if (started && (err = esp_mqtt_client_stop(client)) != ESP_OK) {
        ESP_LOGW(TAG, "MQTT stop failed: %s", esp_err_to_name(err));
    }
    if ((err = esp_mqtt_client_destroy(client)) != ESP_OK) {
        ESP_LOGW(TAG, "MQTT destroy failed: %s", esp_err_to_name(err));
    }
    vEventGroupDelete(events);
    return delivered;
}
