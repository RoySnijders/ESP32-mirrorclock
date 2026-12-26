#include "time_sync.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "mqtt_report.h"

static const char *TAG = "network";
static bool netif_initialized;
static bool event_loop_initialized;
#define WIFI_CONNECTED BIT0
#define WIFI_DISCONNECTED BIT1

/* ESP32 ROM/PHY interface: undocumented and uncalibrated. */
extern uint8_t temprature_sens_read(void);

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    EventGroupHandle_t events = arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected, reason=%u", event->reason);
        xEventGroupClearBits(events, WIFI_CONNECTED);
        xEventGroupSetBits(events, WIFI_DISCONNECTED);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(events, WIFI_CONNECTED);
    }
}

static TickType_t remaining_ticks(int64_t deadline_us, int max_ms)
{
    int64_t ms = (deadline_us - esp_timer_get_time()) / 1000;
    if (ms <= 0) {
        return 0;
    }
    if (ms > max_ms) {
        ms = max_ms;
    }
    TickType_t ticks = pdMS_TO_TICKS((uint32_t)ms);
    return ticks ? ticks : 1;
}

static bool run_network(const mqtt_report_t *extra_report, int64_t deadline_us)
{
    bool report_update = extra_report != NULL;
    bool ok = false, started = false, initialized = false, sntp = false;
    bool wifi_handler = false, ip_handler = false;
    EventGroupHandle_t events = NULL;
    esp_netif_t *netif = NULL;
    esp_event_handler_instance_t wifi_instance = NULL, ip_instance = NULL;
    esp_err_t err;

    if (!CONFIG_MIRROR_WIFI_SSID[0] ||
        (!report_update && (!CONFIG_MIRROR_NTP_SERVER_1[0] ||
                            !CONFIG_MIRROR_NTP_SERVER_2[0]))) {
        ESP_LOGW(TAG, "Configure Wi-Fi SSID and both NTP servers in menuconfig");
        return false;
    }
    events = xEventGroupCreate();
    if (!events) {
        ESP_LOGW(TAG, "Could not allocate Wi-Fi event group");
        return false;
    }
#define CHECK(call) do { \
    err = (call); \
    if (err != ESP_OK) { \
        ESP_LOGW(TAG, "%s failed: %s", #call, esp_err_to_name(err)); \
        goto cleanup; \
    } \
} while (0)
    if (!netif_initialized) {
        CHECK(esp_netif_init());
        netif_initialized = true;
    }
    if (!event_loop_initialized) {
        CHECK(esp_event_loop_create_default());
        event_loop_initialized = true;
    }
    netif = esp_netif_create_default_wifi_sta();
    if (!netif) {
        ESP_LOGW(TAG, "Could not create Wi-Fi station interface");
        goto cleanup;
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    CHECK(esp_wifi_init(&init));
    initialized = true;
    CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_event, events, &wifi_instance));
    wifi_handler = true;
    CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                              wifi_event, events, &ip_instance));
    ip_handler = true;
    wifi_config_t config = {0};
    if (strlen(CONFIG_MIRROR_WIFI_SSID) > sizeof(config.sta.ssid) ||
        strlen(CONFIG_MIRROR_WIFI_PASSWORD) > sizeof(config.sta.password)) {
        ESP_LOGW(TAG, "Wi-Fi SSID or password is too long");
        goto cleanup;
    }
    memcpy(config.sta.ssid, CONFIG_MIRROR_WIFI_SSID, strlen(CONFIG_MIRROR_WIFI_SSID));
    memcpy(config.sta.password, CONFIG_MIRROR_WIFI_PASSWORD,
           strlen(CONFIG_MIRROR_WIFI_PASSWORD));
    CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    CHECK(esp_wifi_start());
    started = true;

    for (int attempt = 1; attempt <= 3 && remaining_ticks(deadline_us, 1); ++attempt) {
        ESP_LOGI(TAG, "Wi-Fi attempt %d/3", attempt);
        xEventGroupClearBits(events, WIFI_DISCONNECTED | WIFI_CONNECTED);
        err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi connect: %s", esp_err_to_name(err));
            continue;
        }
        EventBits_t bits = xEventGroupWaitBits(events, WIFI_CONNECTED | WIFI_DISCONNECTED,
                                               pdFALSE, pdFALSE,
                                               remaining_ticks(deadline_us, 7000));
        if (bits & WIFI_CONNECTED) {
            break;
        }
        if (!(bits & WIFI_DISCONNECTED)) {
            err = esp_wifi_disconnect();
            if (err == ESP_OK) {
                bits = xEventGroupWaitBits(events, WIFI_DISCONNECTED, pdFALSE, pdFALSE,
                                           remaining_ticks(deadline_us, 1000));
                if (!(bits & WIFI_DISCONNECTED)) {
                    ESP_LOGW(TAG, "Wi-Fi disconnect not confirmed");
                    goto cleanup;
                }
            } else if (err != ESP_ERR_WIFI_NOT_CONNECT) {
                ESP_LOGW(TAG, "Wi-Fi disconnect: %s", esp_err_to_name(err));
                goto cleanup;
            }
        }
    }
    if (!(xEventGroupGetBits(events) & WIFI_CONNECTED)) {
        ESP_LOGW(TAG, "Wi-Fi connection timed out");
        goto cleanup;
    }
    mqtt_report_t report = extra_report ? *extra_report : (mqtt_report_t){0};
    wifi_ap_record_t ap;
    err = esp_wifi_sta_get_ap_info(&ap);
    if (err == ESP_OK) {
        report.wifi_rssi_valid = true;
        report.wifi_rssi_dbm = ap.rssi;
        ESP_LOGI(TAG, "Wi-Fi RSSI=%d dBm", ap.rssi);
    } else {
        ESP_LOGW(TAG, "Wi-Fi RSSI unavailable: %s", esp_err_to_name(err));
    }
    report.temperature_valid = true;
    report.temperature_fahrenheit = temprature_sens_read();
    if (report_update) {
        ok = mqtt_publish_report(&report, deadline_us);
        goto cleanup;
    }
    int64_t mqtt_deadline = esp_timer_get_time() + 4000000;
    if (mqtt_deadline > deadline_us) {
        mqtt_deadline = deadline_us;
    }
    if (!mqtt_publish_report(&report, mqtt_deadline)) {
        ESP_LOGW(TAG, "Initial MQTT telemetry was not fully delivered");
    }
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_IMMED);
    esp_sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
    esp_sntp_setservername(0, CONFIG_MIRROR_NTP_SERVER_1);
    esp_sntp_setservername(1, CONFIG_MIRROR_NTP_SERVER_2);
    esp_sntp_init();
    sntp = true;
    if (!esp_sntp_enabled()) {
        ESP_LOGW(TAG, "SNTP failed to start");
        goto cleanup;
    }
    int64_t ntp_deadline = esp_timer_get_time() + 12000000;
    if (ntp_deadline > deadline_us) {
        ntp_deadline = deadline_us;
    }
    bool synchronized = false;
    while (remaining_ticks(ntp_deadline, 1)) {
        if (esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
            synchronized = true;
            break;
        }
        vTaskDelay(remaining_ticks(ntp_deadline, 250));
    }
    if (!synchronized) {
        ESP_LOGW(TAG, "SNTP did not synchronize before deadline");
        goto cleanup;
    }
    ESP_LOGI(TAG, "SNTP synchronized");
    ok = true;

cleanup:
    if (sntp) {
        esp_sntp_stop();
    }
    if (started && (err = esp_wifi_stop()) != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi stop: %s", esp_err_to_name(err));
        ok = false;
    }
    if (wifi_handler) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_instance);
    }
    if (ip_handler) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_instance);
    }
    if (initialized && (err = esp_wifi_deinit()) != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi deinit: %s", esp_err_to_name(err));
        ok = false;
    }
    if (netif) {
        esp_netif_destroy_default_wifi(netif);
    }
    vEventGroupDelete(events);
#undef CHECK
    return ok;
}

bool sync_network_time(int64_t deadline_us)
{
    return run_network(NULL, deadline_us);
}

bool publish_ble_report(int64_t deadline_us, const ble_sync_result_t *ble,
                        bool clock_updated, time_t sync_epoch)
{
    const mqtt_report_t report = {
        .ble_rssi_dbm = ble->rssi_dbm,
        .ble_rssi_count = ble->rssi_count,
        .clock_updated = clock_updated,
        .sync_epoch = sync_epoch,
    };
    return run_network(&report, deadline_us);
}
