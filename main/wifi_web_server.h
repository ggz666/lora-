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
} tracker_data_t;

// 获取全局数据的指针
tracker_data_t* get_tracker_data(void);

// 初始化 WiFi AP 和 HTTP Server
void wifi_web_server_init(void);

#ifdef __cplusplus
}
#endif
