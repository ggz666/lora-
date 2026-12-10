#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double lat;
    char lat_dir;
    double lon;
    char lon_dir;
    float altitude;
    float speed;
    float course;
    float hdop;
    int satellites;
    char utc_time[12];
    char utc_date[12];
    char last_rx_msg[128];
    char last_tx_msg[128];
    int rx_count;
    int tx_count;
    float temp;
    float hum;
    int is_sos;
} tracker_data_t;

// 获取全局数据的指针
tracker_data_t* get_tracker_data(void);

// 初始化 WiFi AP 和 HTTP Server
void wifi_web_server_init(void);

#ifdef __cplusplus
}
#endif
