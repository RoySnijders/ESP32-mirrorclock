#include <inttypes.h>
#include <stdint.h>
#include <time.h>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "ble_client.h"
#include "schedule.h"
#include "time_sync.h"

static const char *TAG = "mirror";
static bool timezone_ready;
RTC_DATA_ATTR static uint32_t wake_generation;
RTC_DATA_ATTR static uint32_t total_ble_attempts;
RTC_DATA_ATTR static uint32_t failed_wakes;
RTC_DATA_ATTR static time_t last_sync_epoch;
RTC_DATA_ATTR static int last_sync_date;

static void enter_sleep(void)
{
    time_t now;
    time(&now);
    time_t next = (timezone_ready && now >= 1704067200) ? schedule_next(now) : (time_t)-1;
    uint64_t seconds = 900;
    if (next != (time_t)-1 && next > now) {
        seconds = (uint64_t)(next - now);
        struct tm local;
        char text[40];
        localtime_r(&next, &local);
        strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %Z", &local);
        ESP_LOGI(TAG, "Next scheduled wake: %s, in %" PRIu64 " s", text, seconds);
    } else {
        ESP_LOGW(TAG, "No trustworthy schedule; retrying in 900 s");
    }
    esp_err_t err = esp_sleep_enable_timer_wakeup(seconds * 1000000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Timer wake setup failed: %s", esp_err_to_name(err));
        esp_restart();
    }
#if CONFIG_IDF_TARGET_ESP32
    err = rtc_gpio_init(GPIO_NUM_0);
    if (err == ESP_OK) {
        err = rtc_gpio_set_direction(GPIO_NUM_0, RTC_GPIO_MODE_INPUT_ONLY);
    }
    if (err == ESP_OK) {
        err = rtc_gpio_pullup_en(GPIO_NUM_0);
    }
    if (err == ESP_OK) {
        err = rtc_gpio_pulldown_dis(GPIO_NUM_0);
    }
    if (err == ESP_OK) {
        esp_rom_delay_us(100);
    }
    if (err == ESP_OK && rtc_gpio_get_level(GPIO_NUM_0) != 0) {
        err = esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "BOOT button wake enabled on GPIO0");
        }
    } else if (err == ESP_OK) {
        ESP_LOGW(TAG, "BOOT button held; button wake disabled until next timer wake");
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BOOT button wake setup failed: %s", esp_err_to_name(err));
    }
#endif
    ESP_LOGI(TAG, "Sleeping; last sync epoch=%" PRId64 " date=%d, failed wakes=%" PRIu32,
             (int64_t)last_sync_epoch, last_sync_date, failed_wakes);
    esp_deep_sleep_start();
}

void app_main(void)
{
    ++wake_generation;
    ESP_LOGI(TAG, "Wake gen=%" PRIu32 ", total BLE attempts=%" PRIu32,
             wake_generation, total_ble_attempts);
    timezone_ready = schedule_init_timezone();
    if (!timezone_ready) {
        ESP_LOGW(TAG, "Failed to configure timezone");
        ++failed_wakes;
        enter_sleep();
        return;
    }
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
        ESP_LOGI(TAG, "Manual synchronization requested by BOOT button");
    }
    int64_t deadline = esp_timer_get_time() + 55LL * 1000000;
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS init failed: %s", esp_err_to_name(err));
        ++failed_wakes;
        enter_sleep();
        return;
    }
    if (!sync_network_time(deadline)) {
        ++failed_wakes;
        enter_sleep();
        return;
    }
    ble_sync_result_t ble;
    bool clock_updated = mirror_ble_sync(deadline, &ble);
    if (clock_updated) {
        struct tm local;
        time(&last_sync_epoch);
        localtime_r(&last_sync_epoch, &local);
        last_sync_date = (local.tm_year + 1900) * 10000 +
                         (local.tm_mon + 1) * 100 + local.tm_mday;
        failed_wakes = 0;
    } else {
        ++failed_wakes;
    }
    if (clock_updated || ble.rssi_count) {
        int64_t report_deadline = esp_timer_get_time() + 20LL * 1000000;
        if (!publish_ble_report(report_deadline, &ble, clock_updated, last_sync_epoch)) {
            ESP_LOGW(TAG, "MQTT report was not fully delivered");
        }
    }
    total_ble_attempts += ble.attempts;
    enter_sleep();
}
