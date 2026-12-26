set(gpio_component driver)
set(mqtt_component mqtt)
if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
    set(gpio_component esp_driver_gpio)
    set(mqtt_component espressif__mqtt)
endif()

idf_component_register(
    SRCS "app_main.c" "time_sync.c" "schedule.c" "ble_client.c" "mqtt_report.c"
    INCLUDE_DIRS "."
    REQUIRES bt esp_wifi esp_event esp_netif nvs_flash esp_timer lwip ${gpio_component} ${mqtt_component}
)
