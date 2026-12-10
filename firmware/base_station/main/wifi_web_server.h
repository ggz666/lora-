#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float lat;
    char lat_dir;
    float lon;
    char lon_dir;
    float altitude;
    char last_rx_msg[128];
    char last_tx_msg[128];
    int rx_count;
    int tx_count;
    float temp;
    float hum;
    int is_sos;
} tracker_data_t;

// Get pointer to tracker data
tracker_data_t* get_tracker_data(void);

// 初始化 WiFi AP 和 HTTP Server
void wifi_web_server_init(void);

#ifdef __cplusplus
}
#endif
