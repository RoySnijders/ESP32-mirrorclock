#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mqtt_report.h"
#include "test_stubs.h"

struct test_events {
    EventBits_t bits;
};
struct test_client {
    int unused;
};

static struct test_events events;
static struct test_client client;
static test_event_handler_t event_handler;
static void *handler_arg;
static int scenario, published, destroyed;
static struct {
    char topic[64];
    char payload[128];
    int retain;
} messages[6];

int64_t esp_timer_get_time(void) { return 1000000; }
const char *esp_err_to_name(esp_err_t err) { (void)err; return "test error"; }
EventGroupHandle_t xEventGroupCreate(void) { events.bits = 0; return &events; }
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits)
{
    return group->bits |= bits;
}
EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits,
                                int clear, int all, TickType_t ticks)
{
    (void)all;
    (void)ticks;
    EventBits_t result = group->bits;
    if (clear && (result & bits)) {
        group->bits &= ~bits;
    }
    return result;
}
void vEventGroupDelete(EventGroupHandle_t group) { (void)group; }

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config)
{
    assert(strcmp(config->broker.address.uri, "mqtt://test-broker:1883") == 0);
    assert(config->network.disable_auto_reconnect);
    return &client;
}
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t c, int32_t id,
                                         test_event_handler_t handler, void *arg)
{
    (void)c;
    (void)id;
    event_handler = handler;
    handler_arg = arg;
    return ESP_OK;
}
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t c)
{
    (void)c;
    esp_mqtt_event_t event = {0};
    event_handler(handler_arg, NULL,
                  scenario == 2 ? MQTT_EVENT_DISCONNECTED : MQTT_EVENT_CONNECTED, &event);
    return ESP_OK;
}
int esp_mqtt_client_publish(esp_mqtt_client_handle_t c, const char *topic,
                            const char *payload, int length, int qos, int retain)
{
    (void)c;
    assert(published < 6);
    assert(qos == 1);
    assert(length > 0 && (size_t)length < sizeof(messages[0].payload));
    assert(strlen(topic) < sizeof(messages[0].topic));
    strcpy(messages[published].topic, topic);
    memcpy(messages[published].payload, payload, length);
    messages[published].payload[length] = '\0';
    messages[published].retain = retain;
    ++published;
    int id = 41 + published;
    if (scenario == 0 || (scenario == 3 && published == 1)) {
        esp_mqtt_event_t event = {.msg_id = id};
        event_handler(handler_arg, NULL, MQTT_EVENT_PUBLISHED, &event);
    }
    return id;
}
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t c)
{
    (void)c;
    return ESP_OK;
}
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t c)
{
    (void)c;
    ++destroyed;
    return ESP_OK;
}

int main(void)
{
    const int8_t ble_rssi[] = {-67, -71};
    mqtt_report_t report = {
        .clock_updated = true,
        .sync_epoch = 1798200000,
        .wifi_rssi_valid = true,
        .wifi_rssi_dbm = -83,
        .ble_rssi_dbm = ble_rssi,
        .ble_rssi_count = 2,
        .temperature_valid = true,
        .temperature_fahrenheit = 77,
    };
    assert(mqtt_publish_report(&report, 2000000));
    assert(published == 5 && destroyed == 1);
    assert(strcmp(messages[0].topic, "mirrorclock/sync") == 0);
    assert(strcmp(messages[0].payload, "{\"status\":\"write_acknowledged\","
                  "\"timestamp\":\"2026-12-25T12:00:00Z\",\"epoch\":1798200000}") == 0);
    assert(messages[0].retain == 0);
    assert(strcmp(messages[1].topic, "mirrorclock/wifi_rssi") == 0);
    assert(strcmp(messages[1].payload, "-83") == 0 && messages[1].retain == 1);
    assert(strcmp(messages[2].topic, "mirrorclock/ble_rssi") == 0);
    assert(strcmp(messages[2].payload, "-67") == 0 && messages[2].retain == 1);
    assert(strcmp(messages[3].topic, "mirrorclock/ble_rssi") == 0);
    assert(strcmp(messages[3].payload, "-71") == 0 && messages[3].retain == 1);
    assert(strcmp(messages[4].topic, "mirrorclock/temperature") == 0);
    assert(strcmp(messages[4].payload, "25.0") == 0 && messages[4].retain == 1);

    published = 0;
    report.clock_updated = false;
    report.wifi_rssi_valid = false;
    report.ble_rssi_count = 0;
    report.temperature_fahrenheit = 31;
    assert(mqtt_publish_report(&report, 2000000));
    assert(published == 1 && strcmp(messages[0].payload, "-0.6") == 0);

    published = 0;
    report.wifi_rssi_valid = true;
    scenario = 3;
    assert(!mqtt_publish_report(&report, 2000000));
    assert(published == 2);

    published = 0;
    scenario = 1;
    assert(!mqtt_publish_report(&report, 2000000));
    assert(published == 1);

    published = 0;
    scenario = 2;
    assert(!mqtt_publish_report(&report, 2000000));
    assert(published == 0);

    assert(!mqtt_publish_report(&report, 1000000));
    assert(published == 0 && destroyed == 5);
    puts("MQTT report tests passed");
    return 0;
}
