#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/i2c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "wifi_web_server.h"
#include "lora_sx1268.h"

static const char *TAG = "TRACKER_NODE";

// --- SOS Relay Logic ---
typedef struct {
    char id_name[32];
    bool is_in_danger;
} user_sos_state_t;

#define MAX_TRACKED_USERS 20
static user_sos_state_t sos_states[MAX_TRACKED_USERS];
static int sos_states_count = 0;

typedef struct {
    char msg[128];
    int relay_count;
    int64_t next_relay_time;
} sos_relay_task_t;

#define MAX_RELAY_TASKS 5
static sos_relay_task_t relay_queue[MAX_RELAY_TASKS];

// ---- 协议 v2：序号与「已送达」确认 ----
// 每帧带上自增 SEQ，基站转发到服务端后，服务端回 ACK,<ID>,<SEQ>；
// 基站再通过 LoRa 广播这条 ACK。节点据此知道「有人收到了」。
static uint16_t tx_seq = 0;
static bool own_sos_acked = false;

// ACK 去重表：同一 (ID,SEQ) 只往报警人方向转发一次，避免 ACK 风暴
#define ACK_SEEN_MAX 8
static char ack_seen_key[ACK_SEEN_MAX][48];
static int64_t ack_seen_ts[ACK_SEEN_MAX];
static int ack_seen_idx = 0;


#define LED_PIN 38 // 默认使用 GPIO 38 (如果板子不同，请修改)

// ---- 节点身份 ----
// 每块佩戴节点烧录前改成唯一的短 ID（纯 ASCII、不含逗号，<= 16 字节），
// 例如 "n01" / "n02" / "teamA-3"。该 ID 会作为 CSV 状态帧的第 1 个字段，
// 基站与网页端用它区分不同人员，SOS 去重与接力也按它做键。
#define NODE_ID "node-01"


// --- GPS UART Configuration ---
#define GPS_UART_NUM      UART_NUM_1
// 既然 IO16 死活没数据，我们死马当活马医，直接把它俩翻转过来试试！
#define GPS_TX_PIN        16
#define GPS_RX_PIN        17
#define GPS_BAUD_RATE     9600
#define BUF_SIZE          1024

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
    tracker_data_t *data = get_tracker_data();
    
    // Check if it's a GGA sentence (contains altitude and satellites)
    if (strncmp(line, "$GNGGA", 6) == 0 || strncmp(line, "$GPGGA", 6) == 0) {
        char *token;
        char *rest = line;
        int field = 0;
        
        char lat_str[20] = {0};
        char lat_dir = '-';
        char lon_str[20] = {0};
        char lon_dir = '-';
        char sat_str[10] = {0};
        char hdop_str[10] = {0};
        char alt_str[20] = {0};
        char time_str[20] = {0};
        
        while ((token = strsep(&rest, ",")) != NULL) {
            if (field == 1) strncpy(time_str, token, sizeof(time_str)-1);
            else if (field == 2) strncpy(lat_str, token, sizeof(lat_str)-1);
            else if (field == 3 && strlen(token) > 0) lat_dir = token[0];
            else if (field == 4) strncpy(lon_str, token, sizeof(lon_str)-1);
            else if (field == 5 && strlen(token) > 0) lon_dir = token[0];
            else if (field == 7) strncpy(sat_str, token, sizeof(sat_str)-1);
            else if (field == 8) strncpy(hdop_str, token, sizeof(hdop_str)-1);
            else if (field == 9) strncpy(alt_str, token, sizeof(alt_str)-1);
            field++;
        }
        
        if (strlen(lat_str) > 0 && strlen(lon_str) > 0) {
            float new_lat = atof(lat_str);
            float new_lon = atof(lon_str);
            float new_alt = atof(alt_str);
            
            data->satellites = atoi(sat_str);
            if(strlen(hdop_str) > 0) data->hdop = atof(hdop_str);
            if(strlen(time_str) > 0) strncpy(data->utc_time, time_str, sizeof(data->utc_time)-1);

            // 1. 高度滤波：3 阶滑动平均滤波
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

            // 2. 经纬度：将 NMEA 的 DDMM.MMMMM 格式转换为纯十进制度数 DD.DDDDDD
            // 注意：不能直接去掉这一步，否则地图上会显示 3424 这种超出 90 度的无效坐标！
            int lat_deg = (int)(new_lat / 100);
            double lat_min = new_lat - lat_deg * 100.0;
            double dec_lat = lat_deg + (lat_min / 60.0);
            
            int lon_deg = (int)(new_lon / 100);
            double lon_min = new_lon - lon_deg * 100.0;
            double dec_lon = lon_deg + (lon_min / 60.0);
            
            static double smoothed_lat = 0;
            static double smoothed_lon = 0;
            if (smoothed_lat == 0 || smoothed_lon == 0) {
                smoothed_lat = dec_lat;
                smoothed_lon = dec_lon;
            } else {
                smoothed_lat = 0.3 * dec_lat + 0.7 * smoothed_lat;
                smoothed_lon = 0.3 * dec_lon + 0.7 * smoothed_lon;
            }
            data->lat = smoothed_lat;
            data->lon = smoothed_lon;
            
            data->lat_dir = lat_dir;
            data->lon_dir = lon_dir;
        }
    } 
    // Check if it's an RMC sentence (contains speed)
    else if (strncmp(line, "$GNRMC", 6) == 0 || strncmp(line, "$GPRMC", 6) == 0) {
        char *token;
        char *rest = line;
        int field = 0;
        char time_str[20] = {0};
        char speed_str[20] = {0};
        char course_str[20] = {0};
        char date_str[20] = {0};
        
        while ((token = strsep(&rest, ",")) != NULL) {
            if (field == 1) strncpy(time_str, token, sizeof(time_str)-1);
            else if (field == 7) strncpy(speed_str, token, sizeof(speed_str)-1);
            else if (field == 8) strncpy(course_str, token, sizeof(course_str)-1);
            else if (field == 9) strncpy(date_str, token, sizeof(date_str)-1);
            field++;
        }
        
        if (strlen(time_str) > 0) strncpy(data->utc_time, time_str, sizeof(data->utc_time)-1);
        if (strlen(date_str) > 0) strncpy(data->utc_date, date_str, sizeof(data->utc_date)-1);
        if (strlen(course_str) > 0) data->course = atof(course_str);
        
        if (strlen(speed_str) > 0) {
            float raw_speed_knots = atof(speed_str);
            float raw_speed_kmh = raw_speed_knots * 1.852f;
            
            // 速度滤波 (EMA Filter: 20%新权重 + 80%老权重)
            if (data->speed == 0) {
                data->speed = raw_speed_kmh;
            } else {
                float alpha = 0.2f;
                data->speed = (alpha * raw_speed_kmh) + ((1.0f - alpha) * data->speed);
            }
            
            // 静止死区：如果速度极小 (<1.5km/h)，强制归零防止原地跳动漂移
            if (data->speed < 1.5f) {
                data->speed = 0.0f;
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
        last_x = x; last_y = y; last_z = z;

        // 【新逻辑 1：物理撞击触发】不再要求失重！只要受到较大撞击 (加速度突变 > 2.5g)
        if (diff_total > 2.5f) {
            if (!is_shocked) {
                ESP_LOGW(TAG, "Impact detected (%.2f g)! Checking for 5s inactivity...", diff_total);
                is_shocked = true;
            }
            shock_time = esp_timer_get_time() / 1000;
        }

        if (is_shocked) {
            int64_t current_time = esp_timer_get_time() / 1000;
            // 撞击发生 1 秒缓冲期后，如果板子还在晃动 (> 0.4g)，说明人没事，取消报警
            if (diff_total > 0.4f && (current_time - shock_time > 1000)) {
                ESP_LOGI(TAG, "Movement detected. Fall alert cancelled.");
                is_shocked = false;
            } 
            // 撞击缓冲期(1秒)结束后，再严格监视 5 秒钟（共计 6 秒），如果一直安静，触发 SOS！
            else if (current_time - shock_time > 6000) {
                ESP_LOGE(TAG, "ALERT! Impact followed by 1s buffer + 5s inactivity. Triggering SOS!");
                get_tracker_data()->is_sos = 1;
                is_shocked = false;
            }
        }

        // 【新逻辑 2：物理按键触发】长按 BOOT 键 3 秒钟，直接触发 SOS
        static int btn_press_time = 0;
        if (gpio_get_level(0) == 0) { // GPIO 0 通常是板子上的 BOOT 按键
            btn_press_time++;
            if (btn_press_time >= 30) { // 10Hz * 3秒 = 30次
                ESP_LOGE(TAG, "MANUAL SOS BUTTON PRESSED!");
                get_tracker_data()->is_sos = 1;
                btn_press_time = -100; // 防止松开前无限触发
            }
        } else {
            if (btn_press_time > 0) btn_press_time = 0;
            if (btn_press_time < 0) btn_press_time++; // 简单的冷却机制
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

static bool ack_is_new(const char *key) {
    int64_t now = esp_timer_get_time() / 1000;
    for (int i = 0; i < ACK_SEEN_MAX; i++) {
        if (ack_seen_key[i][0] != '\0' && strcmp(ack_seen_key[i], key) == 0 &&
            (now - ack_seen_ts[i]) < 300000) {
            return false;
        }
    }
    strncpy(ack_seen_key[ack_seen_idx], key, sizeof(ack_seen_key[0]) - 1);
    ack_seen_key[ack_seen_idx][sizeof(ack_seen_key[0]) - 1] = '\0';
    ack_seen_ts[ack_seen_idx] = now;
    ack_seen_idx = (ack_seen_idx + 1) % ACK_SEEN_MAX;
    return true;
}

// 确认已送达后，取消本地还排着的接力任务
static void relay_queue_purge(const char *id_name) {
    size_t n = strlen(id_name);
    if (n == 0) return;
    for (int i = 0; i < MAX_RELAY_TASKS; i++) {
        if (relay_queue[i].relay_count > 0 &&
            strncmp(relay_queue[i].msg, id_name, n) == 0 &&
            relay_queue[i].msg[n] == ',') {
            relay_queue[i].relay_count = 0;
            ESP_LOGI(TAG, "ACK 已送达 %s，取消本地剩余的接力", id_name);
        }
    }
}

// 返回 true 表示这是一帧 ACK（已处理完），调用方应跳过普通数据帧解析
static bool handle_ack_frame(const char *frame) {
    if (strncmp(frame, "ACK,", 4) != 0) return false;

    char ack_id[32] = {0};
    int ack_seq = -1;
    if (sscanf(frame, "ACK,%31[^,],%d", ack_id, &ack_seq) < 1 || ack_id[0] == '\0') {
        return true;
    }

    // 无论这条 ACK 是给谁的，都说明「该报警已被指挥端收到」，本地不必再接力
    relay_queue_purge(ack_id);

    tracker_data_t *data = get_tracker_data();
    if (strcmp(ack_id, NODE_ID) == 0) {
        own_sos_acked = true;
        data->ack_count++;
        ESP_LOGI(TAG, "本机 SOS 已被指挥端确认 (seq=%d)，降低重发频率", ack_seq);
        return true;
    }

    // 别人的 ACK：去重后向报警人方向再转发一次，让多跳之外的报警人也能收到
    char key[48];
    snprintf(key, sizeof(key), "%s:%d", ack_id, ack_seq);
    if (ack_is_new(key)) {
        for (int i = 0; i < MAX_RELAY_TASKS; i++) {
            if (relay_queue[i].relay_count == 0) {
                strncpy(relay_queue[i].msg, frame, 127);
                relay_queue[i].msg[127] = '\0';
                relay_queue[i].relay_count = 1;   // ACK 只转发一次
                relay_queue[i].next_relay_time = (esp_timer_get_time() / 1000) + 1500;
                ESP_LOGI(TAG, "转发 ACK -> %s (seq=%d)", ack_id, ack_seq);
                break;
            }
        }
    }
    return true;
}

static void lora_rx_task(void *arg) {
    uint8_t rx_buf[256];
    uint8_t rx_len;
    
    // 初始进入接收模式
    lora_sx1268_rx_mode();
    
    while(1) {
        if(lora_sx1268_receive(rx_buf, &rx_len)) {
            rx_buf[rx_len] = '\0';
            ESP_LOGI(TAG, "?? LoRa Received: %s", (char*)rx_buf);
            
            tracker_data_t *data = get_tracker_data();
            strncpy(data->last_rx_msg, (char*)rx_buf, sizeof(data->last_rx_msg) - 1);
            data->last_rx_msg[sizeof(data->last_rx_msg) - 1] = '\0';
            data->rx_count++;

            // 协议 v2：ACK 帧单独处理，不走数据帧解析
            bool is_ack = handle_ack_frame((char*)rx_buf);

            if (!is_ack) {
            // 灵活解析逻辑 (CSV: ID,LAT,LON,ALT,SPD,TIME,SOS[,TEMP,HUM,SEQ])
            char id_name[32] = {0};
            int is_sos = 0;
            
            char temp_buf[256];
            strncpy(temp_buf, (char*)rx_buf, sizeof(temp_buf) - 1);
            char *rest = temp_buf;
            char *token;
            int field = 0;
            
            while ((token = strsep(&rest, ",")) != NULL) {
                if (field == 0) strncpy(id_name, token, sizeof(id_name) - 1);
                else if (field == 6) is_sos = atoi(token);
                field++;
            }

            // SOS 触发记录与转发逻辑
            if (strlen(id_name) > 0) {
                int user_idx = -1;
                for (int i = 0; i < sos_states_count; i++) {
                    if (strcmp(sos_states[i].id_name, id_name) == 0) { user_idx = i; break; }
                }
                if (user_idx == -1 && sos_states_count < MAX_TRACKED_USERS) {
                    user_idx = sos_states_count++;
                    strncpy(sos_states[user_idx].id_name, id_name, 31);
                    sos_states[user_idx].is_in_danger = false;
                }

                if (user_idx != -1) {
                    if (is_sos == 1) {
                        if (!sos_states[user_idx].is_in_danger) {
                            sos_states[user_idx].is_in_danger = true;
                            ESP_LOGE(TAG, "\xE2\x9A\xA0\xEF\xB8\x8F NEW SOS FROM %s! Queuing 3x Relay...", id_name);
                            for (int i = 0; i < MAX_RELAY_TASKS; i++) {
                                if (relay_queue[i].relay_count == 0) {
                                    strncpy(relay_queue[i].msg, (char*)rx_buf, 127);
                                    relay_queue[i].msg[127] = '\0'; // 强行截断，防止没有结束符导致越界崩溃
                                    relay_queue[i].relay_count = 3;
                                    relay_queue[i].next_relay_time = (esp_timer_get_time() / 1000) + 1000;
                                    break;
                                }
                            }
                        }
                    } else {
                        if (sos_states[user_idx].is_in_danger) {
                            sos_states[user_idx].is_in_danger = false;
                            ESP_LOGI(TAG, "\xE2\x9C\x85 %s is SAFE now. Cleared SOS state.", id_name);
                        }
                    }
                }
            }
            } // end if (!is_ack)

            // 收到消息闪烁 LED
            gpio_set_level(LED_PIN, 1);
            vTaskDelay(200 / portTICK_PERIOD_MS);
            gpio_set_level(LED_PIN, 0);
            
            // 重新进入连续接收模式
            lora_sx1268_rx_mode();
        }
        
        static int rssi_timer = 0;
        int rssi_dbm = lora_sx1268_get_rssi();
        if (rssi_dbm > -70) {
            if (rssi_timer++ % 100 == 0) {
                ESP_LOGI(TAG, "\xE2\x9A\xA1 RF PHYSICAL SIGNAL DETECTED! RSSI: %d dBm", rssi_dbm);
            }
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

static void tx_task(void *arg) {
    int64_t last_normal_tx = 0;
    while (1) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        tracker_data_t *data = get_tracker_data();
        
        // 1. 处理紧急中继队列
        bool relayed = false;
        for (int i = 0; i < MAX_RELAY_TASKS; i++) {
            if (relay_queue[i].relay_count > 0 && now_ms >= relay_queue[i].next_relay_time) {
                lora_sx1268_send((uint8_t*)relay_queue[i].msg, strlen(relay_queue[i].msg));
                lora_sx1268_rx_mode();
                ESP_LOGW(TAG, "RELAYING SOS: %s (Remaining: %d)", relay_queue[i].msg, relay_queue[i].relay_count - 1);
                
                relay_queue[i].relay_count--;
                relay_queue[i].next_relay_time = now_ms + 5000;
                relayed = true;
                break; // 一次只中继一条
            }
        }
        
        if (relayed) {
            vTaskDelay(1000 / portTICK_PERIOD_MS);
            continue;
        }

        // 2. 处理常规自身数据广播
        // 已收到指挥端 ACK 的话，把 SOS 重发周期从 5 s 放宽到 30 s，
        // 既保留「仍在危险中」的持续刷新，又不再抢占空口。
        int delay_ms = data->is_sos ? (own_sos_acked ? 30000 : 5000) : 10000;
        if (data->lat != 0 && data->lon != 0 && (now_ms - last_normal_tx >= delay_ms)) {
            char loc_time[12] = {0};
            if (strlen(data->utc_time) >= 6) {
                int hh = (data->utc_time[0] - '0') * 10 + (data->utc_time[1] - '0');
                hh = (hh + 8) % 24; // 转换为北京时间
                snprintf(loc_time, sizeof(loc_time), "%02d%c%c%c%c", hh, data->utc_time[2], data->utc_time[3], data->utc_time[4], data->utc_time[5]);
            }

            // 协议 v2 CSV: ID,LAT,LON,ALT,SPD,TIME,SOS,TEMP,HUM,SEQ
            // 末尾三项是新增的：温湿度用于远端判活，SEQ 用于去重与 ACK 匹配
            char msg[128];
            snprintf(msg, sizeof(msg), "%s,%.5f,%.5f,%.1f,%.1f,%s,%d,%.1f,%.0f,%u",
                     NODE_ID, data->lat, data->lon, data->altitude, data->speed, loc_time,
                     data->is_sos, data->temp, data->hum, (unsigned)(tx_seq++ % 10000));
            data->tx_seq = (uint16_t)(tx_seq % 10000);
            strncpy(data->last_tx_msg, msg, sizeof(data->last_tx_msg) - 1);
            data->last_tx_msg[sizeof(data->last_tx_msg) - 1] = '\0';
            lora_sx1268_send((uint8_t*)msg, strlen(msg));
            lora_sx1268_rx_mode();
            data->tx_count++;
            ESP_LOGI(TAG, "Transmitted: %s", msg);
            last_normal_tx = now_ms;
        }

        // 脱离危险后清除「已确认」标记，下次出事重新走完整重发节奏
        if (data->is_sos == 0 && own_sos_acked) {
            own_sos_acked = false;
        }
        
        vTaskDelay(500 / portTICK_PERIOD_MS);
    }
}


void app_main(void) {
    ESP_LOGI(TAG, "Starting Tracker Node...");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);

    // 配置 BOOT 按键 (GPIO 0) 作为 SOS 物理触发输入
    gpio_reset_pin(0);
    gpio_set_direction(0, GPIO_MODE_INPUT);
    gpio_set_pull_mode(0, GPIO_PULLUP_ONLY);

    wifi_web_server_init();
    lora_sx1268_init();

    i2c_master_init();
    
    // 运行 I2C 扫描器
    i2c_scanner();

    lis2dw12_init();
    gps_uart_init();

    xTaskCreate(gps_task, "gps_task", 4096, NULL, 5, NULL);
    xTaskCreate(accel_logic_task, "accel_logic_task", 4096, NULL, 5, NULL);
    xTaskCreate(lora_rx_task, "lora_rx_task", 4096, NULL, 5, NULL);
    xTaskCreate(tx_task, "tx_task", 4096, NULL, 5, NULL);
}
