#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef int esp_err_t;
typedef const char *esp_event_base_t;
typedef uint32_t TickType_t;
typedef uint32_t EventBits_t;
typedef struct test_events *EventGroupHandle_t;
typedef struct test_client *esp_mqtt_client_handle_t;

#define ESP_OK 0
#define ESP_EVENT_ANY_ID (-1)
#define BIT0 (1U << 0)
#define BIT1 (1U << 1)
#define BIT2 (1U << 2)
#define pdFALSE 0
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))

enum {
    MQTT_EVENT_CONNECTED = 1,
    MQTT_EVENT_PUBLISHED,
    MQTT_EVENT_DISCONNECTED,
    MQTT_EVENT_ERROR,
};

typedef struct {
    int error_type;
    int esp_transport_sock_errno;
} esp_mqtt_error_codes_t;

typedef struct {
    int msg_id;
    esp_mqtt_error_codes_t *error_handle;
} esp_mqtt_event_t;

typedef struct {
    struct {
        struct {
            const char *uri;
        } address;
    } broker;
    struct {
        int timeout_ms;
        bool disable_auto_reconnect;
    } network;
} esp_mqtt_client_config_t;

typedef void (*test_event_handler_t)(void *, esp_event_base_t, int32_t, void *);

int64_t esp_timer_get_time(void);
const char *esp_err_to_name(esp_err_t err);
EventGroupHandle_t xEventGroupCreate(void);
EventBits_t xEventGroupSetBits(EventGroupHandle_t events, EventBits_t bits);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t events, EventBits_t bits,
                                int clear, int all, TickType_t ticks);
void vEventGroupDelete(EventGroupHandle_t events);
esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config);
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client, int32_t id,
                                         test_event_handler_t handler, void *arg);
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client);
int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic,
                            const char *payload, int length, int qos, int retain);
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client);
