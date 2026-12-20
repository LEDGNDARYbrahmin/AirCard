idf_component_register(SRCS "main.c" "dns_server.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES esp_wifi esp_http_server spiffs esp_partition mdns nvs_flash esp_netif esp_event esp_timer driver)
