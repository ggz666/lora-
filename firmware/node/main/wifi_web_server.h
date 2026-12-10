#pragma once

#include <stdint.h>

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
    // 协议 v2：本机帧序号，以及指挥端确认次数（收到 ACK 才 +1）
    uint16_t tx_seq;
    int ack_count;
} tracker_data_t;

// 获取全局数据的指针
tracker_data_t* get_tracker_data(void);

// 初始化 WiFi AP 和 HTTP Server
void wifi_web_server_init(void);

#ifdef __cplusplus
}
#endif
