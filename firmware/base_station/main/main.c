#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "driver/i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "wifi_web_server.h"
#include "lora_sx1268.h"

static const char *TAG = "TRACKER_BASE";

// ---- 基站身份 ----
// 基站自身也会把 GPS 位置经 4G DTU 上报，网页端据此显示基站位置。
// 需要部署多台基站时改成不同的短 ID（纯 ASCII、不含逗号）。
#define BASE_STATION_ID "base-01"

#define LED_PIN 38 // 默认使用 GPIO 38 (如果板子不同，请修改)


// --- GPS UART Configuration ---
#define GPS_UART_NUM      UART_NUM_1
#define GPS_TX_PIN        4
#define GPS_RX_PIN        5
#define GPS_BAUD_RATE     9600
#define BUF_SIZE          1024

// --- 4G DTU UART Configuration ---
#define DTU_UART_NUM      UART_NUM_2
#define DTU_TX_PIN        17 // ESP32 TX2
#define DTU_RX_PIN        16 // ESP32 RX2
#define DTU_BAUD_RATE     115200


// --- Accelerometer I2C Configuration ---
#define I2C_MASTER_NUM    I2C_NUM_0
#define I2C_SDA_PIN       39  // Connected to LIS2DW12/SHTC3 SDA
#define I2C_SCL_PIN       40  // Connected to LIS2DW12/SHTC3 SCL
#define I2C_MASTER_FREQ_HZ 100000

#define LIS2DW12_I2C_ADDR 0x18 // 尝试使用 0x19 作为默认 I2C 地址9
#define LIS2DW12_WHO_AM_I 0x0F
#define LIS2DW12_CTRL1    0x20
#define LIS2DW12_OUT_X_L  0x28

// --- Logic Configuration ---
#define SHOCK_THRESHOLD   2.0f   // g
#define IMMOBILE_THRESHOLD 0.2f  // g
#define IMMOBILE_TIME_MS  30000  // 30 seconds

// State variables
#if 0
static bool is_shocked = false;
static int64_t shock_time = 0;
static float shock_altitude = 0.0f;

// I2C Init
static esp_err_t i2c_master_init(void) {
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_SDA_PIN,
        .scl_io_num = I2C_SCL_PIN,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
    };
    i2c_param_config(I2C_MASTER_NUM, &conf);
    return i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0);
}

// LIS2DW12 Init
static void lis2dw12_init(void) {
    uint8_t data[2] = {LIS2DW12_CTRL1, 0x54}; // 100Hz, High-Performance, 14-bit
    i2c_master_write_to_device(I2C_MASTER_NUM, LIS2DW12_I2C_ADDR, data, 2, 1000 / portTICK_PERIOD_MS);
    ESP_LOGI(TAG, "LIS2DW12 Initialized");
}

// Read Acceleration
static void read_acceleration(float *x, float *y, float *z) {
    uint8_t reg = LIS2DW12_OUT_X_L | 0x80; // auto-increment
    uint8_t raw_data[6];
    esp_err_t ret = i2c_master_write_read_device(I2C_MASTER_NUM, LIS2DW12_I2C_ADDR, &reg, 1, raw_data, 6, 100 / portTICK_PERIOD_MS);
    if (ret == ESP_OK) {
        int16_t x_raw = (int16_t)((raw_data[1] << 8) | raw_data[0]);
        int16_t y_raw = (int16_t)((raw_data[3] << 8) | raw_data[2]);
        int16_t z_raw = (int16_t)((raw_data[5] << 8) | raw_data[4]);
        
        // Convert to g (assuming +-2g scale, 14-bit)
        *x = (x_raw >> 2) * 0.244f / 1000.0f;
        *y = (y_raw >> 2) * 0.244f / 1000.0f;
        *z = (z_raw >> 2) * 0.244f / 1000.0f;
    } else {
        // 如果出错，每隔一段时间打印一次错误原因，防止刷屏
        static int err_cnt = 0;
        if (err_cnt++ % 10 == 0) {
            ESP_LOGE(TAG, "I2C 读取失败! 错误码: 0x%X (%s). 请检查接线或地址!", ret, esp_err_to_name(ret));
        }
        *x = *y = *z = 0;
    }
}

#define SHTC3_I2C_ADDR 0x70

static void shtc3_read_temp_hum(float *temp, float *hum) {
    uint8_t wakeup[2] = {0x35, 0x17};
    esp_err_t err1 = i2c_master_write_to_device(I2C_MASTER_NUM, SHTC3_I2C_ADDR, wakeup, 2, pdMS_TO_TICKS(50));
    
    vTaskDelay(pdMS_TO_TICKS(5)); // 等待 5ms 唤醒
    
    uint8_t measure[2] = {0x7C, 0xA2}; // Normal Mode, Clock Stretching ENABLED, Temp First
    esp_err_t err2 = i2c_master_write_to_device(I2C_MASTER_NUM, SHTC3_I2C_ADDR, measure, 2, pdMS_TO_TICKS(50));
    
    vTaskDelay(pdMS_TO_TICKS(20)); // 等待 20ms 测量完成
    
    uint8_t data[6];
    esp_err_t err3 = i2c_master_read_from_device(I2C_MASTER_NUM, SHTC3_I2C_ADDR, data, 6, pdMS_TO_TICKS(50));
    
    uint8_t sleep[2] = {0xB0, 0x98};
    i2c_master_write_to_device(I2C_MASTER_NUM, SHTC3_I2C_ADDR, sleep, 2, pdMS_TO_TICKS(50));
    
    if (err1 == ESP_OK && err2 == ESP_OK && err3 == ESP_OK) {
        uint16_t st = (data[0] << 8) | data[1];
        uint16_t srh = (data[3] << 8) | data[4];
        *temp = -45.0f + 175.0f * ((float)st / 65536.0f);
        *hum = 100.0f * ((float)srh / 65536.0f);
    } else {
        static int err_cnt = 0;
        if (err_cnt++ % 10 == 0) {
            ESP_LOGE("SHTC3", "I2C Error! Wakeup:%s, Measure:%s, Read:%s", 
                     esp_err_to_name(err1), esp_err_to_name(err2), esp_err_to_name(err3));
        }
        *temp = 0;
        *hum = 0;
    }
}

#endif // End of commented out I2C/sensors

// GPS Init
static void gps_uart_init(void) {
    uart_config_t uart_config = {
        .baud_rate = GPS_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_driver_install(GPS_UART_NUM, BUF_SIZE * 2, 0, 0, NULL, 0);
    uart_param_config(GPS_UART_NUM, &uart_config);
    uart_set_pin(GPS_UART_NUM, GPS_TX_PIN, GPS_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    ESP_LOGI(TAG, "GPS UART Initialized");
}

static void parse_nmea_sentence(char *line) {
    // Check if it's a GGA sentence (which contains altitude)
    if (strncmp(line, "$GNGGA", 6) == 0 || strncmp(line, "$GPGGA", 6) == 0) {
        char *token;
        char *rest = line;
        int field = 0;
        
        char lat_str[20] = {0};
        char lat_dir = '-';
        char lon_str[20] = {0};
        char lon_dir = '-';
        char alt_str[20] = {0};
        char time_str[20] = {0};
        
        // strsep correctly handles empty fields like ",," in NMEA strings
        while ((token = strsep(&rest, ",")) != NULL) {
            if (field == 1) strncpy(time_str, token, sizeof(time_str)-1);
            else if (field == 2) strncpy(lat_str, token, sizeof(lat_str)-1);
            else if (field == 3 && strlen(token) > 0) lat_dir = token[0];
            else if (field == 4) strncpy(lon_str, token, sizeof(lon_str)-1);
            else if (field == 5 && strlen(token) > 0) lon_dir = token[0];
            else if (field == 9) strncpy(alt_str, token, sizeof(alt_str)-1);
            field++;
        }
        
        if (strlen(lat_str) > 0 && strlen(lon_str) > 0) {
            ESP_LOGI(TAG, "?? Parsed GPS -> Lat: %s %c, Lon: %s %c, Altitude: %s meters", 
                     lat_str, lat_dir, lon_str, lon_dir, alt_str);
            
            tracker_data_t *data = get_tracker_data();
            float new_lat = atof(lat_str);
            float new_lon = atof(lon_str);
            float new_alt = atof(alt_str);

            // 1. 高度滤波：使用 3 阶滑动平均滤波 (Moving Average Filter)
            // 这样能滤除大部分随机跳动的毛刺，而且延迟只有 ~3 秒，不影响跌落报警
            static float alt_history[3] = {0};
            static int alt_idx = 0;
            static int alt_count = 0;
            
            alt_history[alt_idx] = new_alt;
            alt_idx = (alt_idx + 1) % 3;
            if (alt_count < 3) alt_count++;
            
            float smoothed_alt = 0;
            for (int i = 0; i < alt_count; i++) {
                smoothed_alt += alt_history[i];
            }
            smoothed_alt /= alt_count;
            data->altitude = smoothed_alt;

            // 2. 经纬度滤波：使用指数平滑滤波 (EMA Filter)
            // 减少雷达地图上绿点的抖动闪烁
            if (data->lat == 0 || data->lon == 0) {
                data->lat = new_lat;
                data->lon = new_lon;
            } else {
                float alpha = 0.3f; // 新数据的权重是 30%
                data->lat = (alpha * new_lat) + ((1.0f - alpha) * data->lat);
                data->lon = (alpha * new_lon) + ((1.0f - alpha) * data->lon);
            }
            
            data->lat_dir = lat_dir;
            data->lon_dir = lon_dir;
            if (strlen(time_str) > 0) {
                strncpy(data->utc_time, time_str, sizeof(data->utc_time) - 1);
                data->utc_time[sizeof(data->utc_time) - 1] = '\0';
            }
        }
    }
}

static void gps_task(void *arg) {
    uint8_t *data = (uint8_t *) malloc(BUF_SIZE);
    char line_buf[256];
    int line_len = 0;
    
    // 每 10 秒打印一次状态，防止用户不知道程序还在跑
    int64_t last_status_print = 0;

    while (1) {
        int len = uart_read_bytes(GPS_UART_NUM, data, BUF_SIZE - 1, 1000 / portTICK_PERIOD_MS);
        
        if (len > 0) {
            // 调试用：只要收到数据，每隔 5 秒打印一次原始数据（前 50 个字符）看看长什么样
            if ((esp_timer_get_time() / 1000) - last_status_print > 5000) {
                char raw_preview[64] = {0};
                strncpy(raw_preview, (char*)data, 50);
                ESP_LOGI("GPS_RAW", "UART is ALIVE! Raw data: %s...", raw_preview);
                last_status_print = esp_timer_get_time() / 1000;
            }

            for (int i = 0; i < len; i++) {
                if (data[i] == '\n') {
                    line_buf[line_len] = '\0';
                    parse_nmea_sentence(line_buf);
                    line_len = 0;
                } else if (data[i] != '\r' && line_len < sizeof(line_buf) - 1) {
                    line_buf[line_len++] = data[i];
                }
            }
        } else {
            // 如果 5 秒钟一个字节都没收到，打印警告
            if ((esp_timer_get_time() / 1000) - last_status_print > 5000) {
                ESP_LOGW("GPS_RAW", "No data received on RX pin (IO%d) for 5 seconds...", GPS_RX_PIN);
                last_status_print = esp_timer_get_time() / 1000;
            }
        }
    }
}

#if 0 // Re-disable the following accelerometer tasks

static void accel_logic_task(void *arg) {
    float x, y, z;
    float last_x = 0, last_y = 0, last_z = 0;
    int print_counter = 0;
    
    while (1) {
        read_acceleration(&x, &y, &z);
        
        // 打印加速度计数据，每秒打印一次 (10 * 100ms)
        print_counter++;
        if (print_counter >= 10) {
            ESP_LOGI(TAG, "\xE2\x9B\xB3 Accel Data -> X: %.3f g, Y: %.3f g, Z: %.3f g", x, y, z);
            
            float temp = 0, hum = 0;
            shtc3_read_temp_hum(&temp, &hum);
            if (temp != 0 || hum != 0) {
                get_tracker_data()->temp = temp;
                get_tracker_data()->hum = hum;
                ESP_LOGI(TAG, "\xF0\x9F\x8C\xA1 SHTC3 Data -> Temp: %.1f C, Hum: %.1f %%", temp, hum);
            }
            
            print_counter = 0;
        }

        // 1. 计算总加速度变化量 (判断撞击)
        float diff_total = fabs(x - last_x) + fabs(y - last_y) + fabs(z - last_z);
        // 2. 计算当前绝对合加速度 (判断失重：正常静止是 1g，失重接近 0g)
        float abs_g = sqrt(x*x + y*y + z*z);
        
        last_x = x; last_y = y; last_z = z;

        // 状态机记录最后一次失重的时间
        static int64_t freefall_time = 0;
        if (abs_g < 0.5f) { // 明显失重 (小于 0.5g)
            freefall_time = esp_timer_get_time() / 1000;
        }

        // 如果检测到剧烈震动，并且在过去 1.5 秒内发生过“失重”！
        if (diff_total > 2.5f) { // 提高撞击阈值，过滤普通跑跳
            int64_t current_time = esp_timer_get_time() / 1000;
            if (current_time - freefall_time < 1500) { 
                if (!is_shocked) {
                    ESP_LOGW(TAG, "Freefall + Impact detected! Checking for inactivity...");
                    is_shocked = true;
                }
                shock_time = current_time;
            }
        }

        if (is_shocked) {
            int64_t current_time = esp_timer_get_time() / 1000;
            
            // 撞击发生 1 秒后（缓冲期结束），如果人还在持续乱动 (> 0.4g)
            // 说明可能是普通的跑跳或者剧烈活动，并不是摔倒昏迷，取消报警
            if (diff_total > 0.4f && (current_time - shock_time > 1000)) {
                ESP_LOGI(TAG, "Movement detected (%.2f g) after shock. Fall alert cancelled.", diff_total);
                is_shocked = false;
            } 
            // 如果撞击结束后，持续 5 秒钟几乎没有任何动作（静止不动 < 0.4g）
            // 极大概率是摔倒且无法动弹，触发 SOS
            else if (current_time - shock_time > 5000) {
                ESP_LOGE(TAG, "ALERT! Severe impact followed by 5s of inactivity. Triggering SOS!");
                get_tracker_data()->is_sos = 1;
                is_shocked = false; // 触发完毕，重置状态
            }
        }
        
        vTaskDelay(100 / portTICK_PERIOD_MS); // 10Hz poll
    }
}

static void i2c_scanner(void) {
    ESP_LOGI(TAG, "Starting I2C Scanner...");
    int count = 0;
    for (int i = 1; i < 127; i++) {
        i2c_cmd_handle_t cmd = i2c_cmd_link_create();
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (i << 1) | I2C_MASTER_WRITE, 1);
        i2c_master_stop(cmd);
        esp_err_t ret = i2c_master_cmd_begin(I2C_MASTER_NUM, cmd, 50 / portTICK_PERIOD_MS);
        i2c_cmd_link_delete(cmd);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "--> Found I2C device at address: 0x%02X", i);
            count++;
        }
    }
    if (count == 0) {
        ESP_LOGE(TAG, "No I2C devices found! Please check power, ground, SDA, SCL wiring.");
    }
}

#endif

// ============================================================
// 4G DTU 链路层（协议 v2）
// 解决四个老问题：
//   1. 发送阻塞 LoRa 接收   -> 独立发送任务 + FreeRTOS 队列，接收侧永不阻塞
//   2. 断链静默丢帧         -> 带 SEQ 的帧进待确认表，3 s 未 ACK 重传，最多 3 次
//   3. 不知道链路是否活着    -> 30 s 一次 PING，收到 PONG 才算「串口通 + DTU 在线 + TCP 通」
//   4. 中继风暴             -> 收到 ACK 后通过 LoRa 广播，节点据此停止接力
// ============================================================

#define DTU_Q_DEPTH          16
#define DTU_PENDING_MAX      8
#define DTU_RETRY_MS         3000
#define DTU_MAX_TRIES        3
#define DTU_HEARTBEAT_MS     30000
#define DTU_LINK_TIMEOUT_MS  90000

typedef struct {
    char payload[160];   // 已带 \r\n 的完整一行
    char id[16];
    int  seq;            // -1 表示不需要确认（例如基站自身位置帧）
    bool need_ack;
} dtu_item_t;

typedef struct {
    bool    used;
    char    id[16];
    int     seq;
    char    payload[160];
    uint8_t tries;
    int64_t next_try_ms;
} dtu_pending_t;

static QueueHandle_t     dtu_tx_q = NULL;
static QueueHandle_t     air_tx_q = NULL;
static SemaphoreHandle_t air_mutex = NULL;
static dtu_pending_t     dtu_pending[DTU_PENDING_MAX];
static int64_t           dtu_last_pong_ms = 0;
static uint16_t          base_seq = 0;

static int64_t now_ms(void) {
    return esp_timer_get_time() / 1000;
}

static void dtu_uart_init(void) {
    uart_config_t uart_config = {
        .baud_rate = DTU_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    // 第三个参数是 TX 缓冲：原来是 0（无缓冲，写操作会阻塞），
    // SOS 集中中继时会卡死 LoRa 接收循环，这里给到 2 KB。
    uart_driver_install(DTU_UART_NUM, BUF_SIZE * 2, BUF_SIZE * 2, 0, NULL, 0);
    uart_param_config(DTU_UART_NUM, &uart_config);
    uart_set_pin(DTU_UART_NUM, DTU_TX_PIN, DTU_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    ESP_LOGI(TAG, "4G DTU UART 初始化完成 (TX:%d RX:%d, %d bps, TX 缓冲 2KB)",
             DTU_TX_PIN, DTU_RX_PIN, DTU_BAUD_RATE);
}

// ---------------- 待确认表 ----------------
static void pending_add(const dtu_item_t *item) {
    if (!item->need_ack) return;
    tracker_data_t *data = get_tracker_data();
    for (int i = 0; i < DTU_PENDING_MAX; i++) {
        if (!dtu_pending[i].used) {
            dtu_pending[i].used = true;
            strncpy(dtu_pending[i].id, item->id, sizeof(dtu_pending[i].id) - 1);
            dtu_pending[i].id[sizeof(dtu_pending[i].id) - 1] = '\0';
            dtu_pending[i].seq = item->seq;
            strncpy(dtu_pending[i].payload, item->payload, sizeof(dtu_pending[i].payload) - 1);
            dtu_pending[i].payload[sizeof(dtu_pending[i].payload) - 1] = '\0';
            dtu_pending[i].tries = 1;
            dtu_pending[i].next_try_ms = now_ms() + DTU_RETRY_MS;
            return;
        }
    }
    // 表满：说明链路已经严重拥塞，丢弃最老的一条
    data->dtu_drops++;
    ESP_LOGW(TAG, "待确认表已满，丢弃一帧（累计丢弃 %d）", data->dtu_drops);
}

static int pending_ack(const char *id, int seq) {
    tracker_data_t *data = get_tracker_data();
    int hit = 0;
    for (int i = 0; i < DTU_PENDING_MAX; i++) {
        if (!dtu_pending[i].used) continue;
        if (dtu_pending[i].seq != seq) continue;
        if (strcmp(dtu_pending[i].id, id) != 0) continue;
        dtu_pending[i].used = false;
        data->ack_count++;
        hit++;
    }
    return hit;
}

static void pending_retry(void) {
    tracker_data_t *data = get_tracker_data();
    int64_t t = now_ms();
    for (int i = 0; i < DTU_PENDING_MAX; i++) {
        if (!dtu_pending[i].used) continue;
        if (t < dtu_pending[i].next_try_ms) continue;
        if (dtu_pending[i].tries < DTU_MAX_TRIES) {
            uart_write_bytes(DTU_UART_NUM, dtu_pending[i].payload, strlen(dtu_pending[i].payload));
            dtu_pending[i].tries++;
            dtu_pending[i].next_try_ms = t + DTU_RETRY_MS;
            data->dtu_retries++;
            ESP_LOGW(TAG, "重传 %s seq=%d（第 %d 次）",
                     dtu_pending[i].id, dtu_pending[i].seq, dtu_pending[i].tries);
        } else {
            dtu_pending[i].used = false;
            data->dtu_drops++;
            ESP_LOGE(TAG, "放弃 %s seq=%d：重传 %d 次仍无 ACK（累计丢弃 %d）",
                     dtu_pending[i].id, dtu_pending[i].seq, DTU_MAX_TRIES, data->dtu_drops);
        }
    }
}

// ---------------- 入队（永不阻塞调用者）----------------
static void dtu_enqueue_frame(const char *frame) {
    dtu_item_t item;
    memset(&item, 0, sizeof(item));
    item.seq = -1;

    // 从 CSV 里取 ID（第 1 字段）与 SEQ（第 10 字段，v2 才有）
    char tmp[160];
    strncpy(tmp, frame, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    char *rest = tmp;
    char *tok;
    int field = 0;
    while ((tok = strsep(&rest, ",")) != NULL) {
        if (field == 0) {
            strncpy(item.id, tok, sizeof(item.id) - 1);
        } else if (field == 9) {
            item.seq = atoi(tok);
        }
        field++;
    }

    strncpy(item.payload, frame, sizeof(item.payload) - 3);
    strcat(item.payload, "\r\n");
    item.need_ack = (item.seq >= 0 && item.id[0] != '\0');

    if (xQueueSend(dtu_tx_q, &item, pdMS_TO_TICKS(50)) != pdTRUE) {
        get_tracker_data()->dtu_drops++;
        ESP_LOGW(TAG, "DTU 发送队列已满，丢弃一帧");
    }
}

static void dtu_send_heartbeat(void) {
    const char *ping = "PING\r\n";
    uart_write_bytes(DTU_UART_NUM, ping, strlen(ping));
}

// ---------------- 发送任务 ----------------
static void dtu_tx_task(void *arg) {
    dtu_item_t item;
    int64_t last_hb = 0;

    while (1) {
        pending_retry();

        if (now_ms() - last_hb >= DTU_HEARTBEAT_MS) {
            dtu_send_heartbeat();
            last_hb = now_ms();
        }

        if (xQueueReceive(dtu_tx_q, &item, pdMS_TO_TICKS(100)) == pdTRUE) {
            uart_write_bytes(DTU_UART_NUM, item.payload, strlen(item.payload));
            pending_add(&item);
            ESP_LOGI(TAG, "-> DTU: %s", item.payload);
        }

        // 超过 90 s 没收到 PONG 就认为链路不健康（网页上能看到）
        tracker_data_t *data = get_tracker_data();
        data->dtu_ok = (dtu_last_pong_ms > 0 && (now_ms() - dtu_last_pong_ms) < DTU_LINK_TIMEOUT_MS) ? 1 : 0;
    }
}

// ---------------- 接收任务（解析 PONG / ACK）----------------
static void dtu_rx_task(void *arg) {
    uint8_t byte;
    char line[128];
    int n = 0;

    while (1) {
        int len = uart_read_bytes(DTU_UART_NUM, &byte, 1, pdMS_TO_TICKS(100));
        if (len != 1) continue;

        if (byte == '\n') {
            line[n] = '\0';
            if (n > 0) {
                if (strcmp(line, "PONG") == 0) {
                    dtu_last_pong_ms = now_ms();
                    get_tracker_data()->dtu_ok = 1;
                } else if (strncmp(line, "ACK,", 4) == 0) {
                    char ack_id[16] = {0};
                    int ack_seq = -1;
                    if (sscanf(line, "ACK,%15[^,],%d", ack_id, &ack_seq) >= 1) {
                        int hit = pending_ack(ack_id, ack_seq);
                        ESP_LOGI(TAG, "收到 ACK %s seq=%d（匹配待确认 %d 条）", ack_id, ack_seq, hit);
                        // 通过 LoRa 广播出去，让节点停止接力、报警人知道已送达
                        char air_msg[48];
                        snprintf(air_msg, sizeof(air_msg), "ACK,%s,%d", ack_id, ack_seq);
                        if (xQueueSend(air_tx_q, air_msg, pdMS_TO_TICKS(20)) != pdTRUE) {
                            ESP_LOGW(TAG, "LoRa ACK 队列已满，跳过本次广播");
                        }
                    }
                }
                // 其他内容（DTU 的提示信息等）一律忽略
            }
            n = 0;
        } else if (byte != '\r' && n < (int)sizeof(line) - 1) {
            line[n++] = (char)byte;
        }
    }
}

// ---------------- LoRa 空中发送任务（ACK 回传）----------------
static void air_tx_task(void *arg) {
    char msg[48];
    while (1) {
        if (xQueueReceive(air_tx_q, msg, portMAX_DELAY) == pdTRUE) {
            if (xSemaphoreTake(air_mutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
                lora_sx1268_send((uint8_t*)msg, (uint8_t)strlen(msg));
                lora_sx1268_rx_mode();
                xSemaphoreGive(air_mutex);
                ESP_LOGI(TAG, "LoRa 广播 ACK: %s", msg);
            }
        }
    }
}

// ---------------- LoRa 接收任务 ----------------
static void lora_rx_task(void *arg) {
    uint8_t rx_buf[256];
    uint8_t rx_len;

    if (xSemaphoreTake(air_mutex, portMAX_DELAY) == pdTRUE) {
        lora_sx1268_rx_mode();
        xSemaphoreGive(air_mutex);
    }

    while (1) {
        bool got = false;
        if (xSemaphoreTake(air_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            got = lora_sx1268_receive(rx_buf, &rx_len);
            if (got) {
                lora_sx1268_rx_mode();   // 立刻回到接收态，别占着空口
            }
            xSemaphoreGive(air_mutex);
        }

        if (got) {
            rx_buf[rx_len] = '\0';
            ESP_LOGI(TAG, "LoRa Received: %s", (char*)rx_buf);

            tracker_data_t *data = get_tracker_data();
            strncpy(data->last_rx_msg, (char*)rx_buf, sizeof(data->last_rx_msg) - 1);
            data->last_rx_msg[sizeof(data->last_rx_msg) - 1] = '\0';
            data->rx_count++;

            // 交给发送任务，绝不在接收任务里阻塞写串口
            dtu_enqueue_frame((char*)rx_buf);

            gpio_set_level(LED_PIN, 1);
            vTaskDelay(80 / portTICK_PERIOD_MS);
            gpio_set_level(LED_PIN, 0);
        }

        static int rssi_timer = 0;
        int rssi_dbm = lora_sx1268_get_rssi();
        if (rssi_dbm > -70) {           // 只有极其强烈的信号才打印
            if (rssi_timer++ % 100 == 0) {
                ESP_LOGI(TAG, "\xE2\x9A\xA1 RF PHYSICAL SIGNAL DETECTED! RSSI: %d dBm", rssi_dbm);
            }
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

// ---------------- 基站自身位置上报 ----------------
static void tx_task(void *arg) {
    while (1) {
        tracker_data_t *data = get_tracker_data();
        if (data->lat != 0 && data->lon != 0) {
            char loc_time[12] = {0};
            if (strlen(data->utc_time) >= 6) {
                int hh = (data->utc_time[0] - '0') * 10 + (data->utc_time[1] - '0');
                hh = (hh + 8) % 24;  // 北京时间
                snprintf(loc_time, sizeof(loc_time), "%02d%c%c%c%c", hh,
                         data->utc_time[2], data->utc_time[3], data->utc_time[4], data->utc_time[5]);
            } else {
                strncpy(loc_time, "000000", sizeof(loc_time) - 1);
            }

            // v2 格式：ID,lat,lon,alt,spd,time,sos,temp,hum,seq
            // 基站不测温度，温度/湿度字段留空（服务端会解析成 null）
            char msg[128];
            snprintf(msg, sizeof(msg), "%s,%.5f,%.5f,%.1f,0.0,%s,0,,,%u",
                     BASE_STATION_ID, data->lat, data->lon, data->altitude,
                     loc_time, (unsigned)(base_seq++ % 10000));

            strncpy(data->last_tx_msg, msg, sizeof(data->last_tx_msg) - 1);
            data->last_tx_msg[sizeof(data->last_tx_msg) - 1] = '\0';
            dtu_enqueue_frame(msg);
            ESP_LOGI(TAG, "基站位置入队: %s", msg);
        }

        vTaskDelay(10000 / portTICK_PERIOD_MS);  // 每 10 秒更新一次基站位置
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "Starting LoRa Base Station (protocol v2)...");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);

    air_mutex = xSemaphoreCreateMutex();
    dtu_tx_q = xQueueCreate(DTU_Q_DEPTH, sizeof(dtu_item_t));
    air_tx_q = xQueueCreate(8, 48);
    if (air_mutex == NULL || dtu_tx_q == NULL || air_tx_q == NULL) {
        ESP_LOGE(TAG, "队列/互斥量创建失败，系统无法启动");
        return;
    }

    wifi_web_server_init();
    lora_sx1268_init();
    dtu_uart_init();

    // 基站目前只跑 LoRa + GPS + 4G；
    // 需要本地跌倒检测时把下面两行与 accel_logic_task 的 #if 0 一起打开。
    // i2c_master_init();
    // i2c_scanner();
    // lis2dw12_init();

    gps_uart_init();

    xTaskCreate(gps_task,      "gps_task",      4096, NULL, 5, NULL);
    xTaskCreate(lora_rx_task,  "lora_rx_task",  4096, NULL, 6, NULL);
    xTaskCreate(air_tx_task,   "air_tx_task",   3072, NULL, 6, NULL);
    xTaskCreate(dtu_tx_task,   "dtu_tx_task",   4096, NULL, 5, NULL);
    xTaskCreate(dtu_rx_task,   "dtu_rx_task",   3072, NULL, 5, NULL);
    xTaskCreate(tx_task,       "tx_task",       4096, NULL, 4, NULL);

    ESP_LOGI(TAG, "基站已启动：LoRa 汇聚 + 4G 回传 + ACK 回传 + 心跳");
}
