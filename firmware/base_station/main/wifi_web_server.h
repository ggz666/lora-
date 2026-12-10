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
    char utc_time[12];      // GPS UTC 时间 HHMMSS，用于自身位置上报
    char last_rx_msg[128];
    char last_tx_msg[128];
    int rx_count;
    int tx_count;
    float temp;
    float hum;
    int is_sos;
    // ---- 4G 链路状态（协议 v2 新增，用于区分「没人报警」和「网关掉线」）----
    int ack_count;          // 收到的 ACK 数
    int dtu_drops;          // 队列满/重传耗尽导致的丢弃数
    int dtu_retries;        // 重传次数
    int dtu_ok;             // 最近一次心跳/链路是否正常（1=正常）
} tracker_data_t;

// Get pointer to tracker data
tracker_data_t* get_tracker_data(void);

// 初始化 WiFi AP 和 HTTP Server
void wifi_web_server_init(void);

#ifdef __cplusplus
}
#endif
