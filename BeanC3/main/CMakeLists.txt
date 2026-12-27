idf_component_register(SRCS "main.c" "bridge.c" "a4.c" "a4_wifi.c" "a4_sync.c" "../../Common/protocol.c"
    INCLUDE_DIRS "." "../../Common"
    PRIV_REQUIRES bt nvs_flash esp_driver_spi esp_driver_gpio esp_timer esp_hw_support esp_pm esp_wifi esp_event esp_netif lwip)
