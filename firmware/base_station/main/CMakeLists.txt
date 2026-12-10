idf_component_register(SRCS "main.c" "wifi_web_server.c" "lora_sx1268.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_http_server nvs_flash esp_wifi driver esp_timer freertos)
