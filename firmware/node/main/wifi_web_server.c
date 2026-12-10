#include "wifi_web_server.h"
#include <string.h>
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_http_server.h"

static const char *TAG = "WIFI_WEB";

static tracker_data_t global_data = {
    .lat = 0,
    .lat_dir = '-',
    .lon = 0,
    .lon_dir = '-',
    .altitude = 0,
    .last_rx_msg = "",
    .last_tx_msg = "",
    .rx_count = 0,
    .tx_count = 0,
    .temp = 0,
    .hum = 0,
    .is_sos = 0
};

tracker_data_t* get_tracker_data(void) {
    return &global_data;
}

#include "web_page.h"

static esp_err_t index_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t api_data_get_handler(httpd_req_t *req) {
    char buf[512];
    snprintf(buf, sizeof(buf), 
             "{\"lat\":%f,\"lat_dir\":\"%c\",\"lon\":%f,\"lon_dir\":\"%c\",\"alt\":%f,\"speed\":%.1f,\"course\":%.1f,\"hdop\":%.1f,\"satellites\":%d,\"date\":\"%s\",\"time\":\"%s\",\"msg\":\"%s\",\"tx_msg\":\"%s\",\"rx\":%d,\"tx\":%d,\"temp\":%.1f,\"hum\":%.1f,\"ack\":%d}",
             global_data.lat, global_data.lat_dir, 
             global_data.lon, global_data.lon_dir, 
             global_data.altitude, global_data.speed, global_data.course, global_data.hdop, global_data.satellites,
             global_data.utc_date, global_data.utc_time,
             global_data.last_rx_msg, global_data.last_tx_msg,
             global_data.rx_count, global_data.tx_count,
             global_data.temp, global_data.hum, global_data.ack_count);
             
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

void wifi_web_server_init(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      ESP_ERROR_CHECK(nvs_flash_erase());
      ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = "PCB1",
            .ssid_len = strlen("PCB1"),
            .channel = 1,
            .password = "",
            .max_connection = 4,
            .authmode = WIFI_AUTH_OPEN
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    // 强行把 Wi-Fi 的发射功率从默认的满血版降到极低 (参数是 0.25dBm 为单位，8 代表 2dBm)
    // 这样在只有 USB 没有电池供电的情况下，开启射频的瞬间电流会大幅减小，防止电压跌落引发无限重启！
    esp_wifi_set_max_tx_power(8);

    ESP_LOGI(TAG, "Wi-Fi AP started. SSID: PCB1");

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    
    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t uri_index = {
            .uri       = "/",
            .method    = HTTP_GET,
            .handler   = index_get_handler,
            .user_ctx  = NULL
        };
        httpd_register_uri_handler(server, &uri_index);

        httpd_uri_t uri_api = {
            .uri       = "/api/data",
            .method    = HTTP_GET,
            .handler   = api_data_get_handler,
            .user_ctx  = NULL
        };
        httpd_register_uri_handler(server, &uri_api);
        
        ESP_LOGI(TAG, "HTTP server started");
    }
}
