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
    .tx_count = 0
};

tracker_data_t* get_tracker_data(void) {
    return &global_data;
}

static const char* index_html = "<!DOCTYPE html><html lang='zh'><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width, initial-scale=1.0'><title>Tracker Dashboard</title><style>@import url('https://fonts.googleapis.com/css2?family=Inter:wght@400;600;800&display=swap');body { margin: 0; font-family: 'Inter', sans-serif; background: #0f172a; color: #f8fafc; display: flex; flex-direction: column; align-items: center; min-height: 100vh; }h1 { margin-top: 40px; font-weight: 800; background: linear-gradient(to right, #38bdf8, #818cf8); -webkit-background-clip: text; -webkit-text-fill-color: transparent; }.grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 20px; width: 90%; max-width: 1000px; margin-top: 40px; }.card { background: rgba(30, 41, 59, 0.7); backdrop-filter: blur(10px); border: 1px solid rgba(255,255,255,0.1); border-radius: 16px; padding: 24px; box-shadow: 0 4px 30px rgba(0,0,0,0.1); transition: transform 0.3s ease; }.card:hover { transform: translateY(-5px); }.card h2 { margin-top: 0; font-size: 1.2rem; color: #94a3b8; text-transform: uppercase; letter-spacing: 1px; }.value { font-size: 2.5rem; font-weight: 600; margin: 10px 0; color: #38bdf8; }.subtext { color: #64748b; font-size: 0.9rem; }.log-box { background: #020617; padding: 15px; border-radius: 8px; font-family: monospace; color: #10b981; margin-top: 15px; height: 180px; overflow-y: auto; word-wrap: break-word;}@keyframes pulse { 0% { opacity: 1; } 50% { opacity: 0.5; } 100% { opacity: 1; } }.live-dot { height: 10px; width: 10px; background-color: #ef4444; border-radius: 50%; display: inline-block; margin-right: 10px; animation: pulse 2s infinite; }</style></head><body><h1><span class='live-dot'></span>Tracker Mission Control</h1><div class='grid'><div class='card'><h2>GPS Location</h2><div class='value' id='loc'>Waiting...</div><div class='subtext'>Lat & Lon</div></div><div class='card'><h2>Altitude</h2><div class='value'><span id='alt'>0</span> <span style='font-size:1rem;color:#64748b'>m</span></div><div class='subtext'>Above sea level</div></div><div class='card'><h2>LoRa Stats</h2><div style='display:flex;justify-content:space-between;margin-top:20px;'><div><div class='subtext'>TX</div><div class='value' style='font-size:1.8rem;color:#a855f7' id='tx'>0</div></div><div><div class='subtext'>RX</div><div class='value' style='font-size:1.8rem;color:#10b981' id='rx'>0</div></div></div></div><div class='card' style='grid-column: 1 / -1;'><h2>TX History</h2><div class='log-box' id='tx_msg' style='color:#a855f7'>No messages sent yet.</div><h2 style='margin-top:20px;'>RX History</h2><div class='log-box' id='msg'>No messages received yet.</div></div></div><script>let lastTx = -1; let lastRx = -1; setInterval(() => {fetch('/api/data').then(r => r.json()).then(data => {document.getElementById('loc').innerText = (data.lat == 0 ? 'Searching...' : data.lat.toFixed(5) + ' ' + data.lat_dir + ' , ' + data.lon.toFixed(5) + ' ' + data.lon_dir);document.getElementById('alt').innerText = data.alt.toFixed(1);document.getElementById('tx').innerText = data.tx;document.getElementById('rx').innerText = data.rx;let txBox = document.getElementById('tx_msg');if(data.tx_msg && data.tx !== lastTx) {lastTx = data.tx; let time = new Date().toLocaleTimeString(); let newHtml = `<div>[${time}] ${data.tx_msg}</div>`; if (txBox.innerHTML.includes('No messages')) { txBox.innerHTML = newHtml; } else { txBox.innerHTML = newHtml + txBox.innerHTML; }}let rxBox = document.getElementById('msg');if(data.msg && data.rx !== lastRx) {lastRx = data.rx; let time = new Date().toLocaleTimeString(); let newHtml = `<div>[${time}] ${data.msg}</div>`; if (rxBox.innerHTML.includes('No messages')) { rxBox.innerHTML = newHtml; } else { rxBox.innerHTML = newHtml + rxBox.innerHTML; }}}).catch(e => console.error(e));}, 1000);</script></body></html>";

static esp_err_t index_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t api_data_get_handler(httpd_req_t *req) {
    char buf[384];
    snprintf(buf, sizeof(buf), 
             "{\"lat\":%f,\"lat_dir\":\"%c\",\"lon\":%f,\"lon_dir\":\"%c\",\"alt\":%f,\"msg\":\"%s\",\"tx_msg\":\"%s\",\"rx\":%d,\"tx\":%d}",
             global_data.lat, global_data.lat_dir, 
             global_data.lon, global_data.lon_dir, 
             global_data.altitude, global_data.last_rx_msg, global_data.last_tx_msg,
             global_data.rx_count, global_data.tx_count);
             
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
            .ssid = "Meshtastic_DIY",
            .ssid_len = strlen("Meshtastic_DIY"),
            .channel = 1,
            .password = "",
            .max_connection = 4,
            .authmode = WIFI_AUTH_OPEN
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Wi-Fi AP started. SSID: Meshtastic_DIY");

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
