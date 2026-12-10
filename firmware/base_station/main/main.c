#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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
        
        // strsep correctly handles empty fields like ",," in NMEA strings
        while ((token = strsep(&rest, ",")) != NULL) {
            if (field == 2) strncpy(lat_str, token, sizeof(lat_str)-1);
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

static void dtu_uart_init(void) {
    uart_config_t uart_config = {
        .baud_rate = DTU_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_driver_install(DTU_UART_NUM, BUF_SIZE * 2, 0, 0, NULL, 0);
    uart_param_config(DTU_UART_NUM, &uart_config);
    uart_set_pin(DTU_UART_NUM, DTU_TX_PIN, DTU_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    ESP_LOGI(TAG, "4G DTU UART Initialized on TX:%d RX:%d", DTU_TX_PIN, DTU_RX_PIN);
}

static void lora_rx_task(void *arg) {
    uint8_t rx_buf[256];
    uint8_t rx_len;
    
    // 初始进入接收模式
    lora_sx1268_rx_mode();
    
    while(1) {
        if(lora_sx1268_receive(rx_buf, &rx_len)) {
            rx_buf[rx_len] = '\0';
            ESP_LOGI(TAG, "LoRa Received: %s", (char*)rx_buf);
            
            tracker_data_t *data = get_tracker_data();
            strncpy(data->last_rx_msg, (char*)rx_buf, sizeof(data->last_rx_msg) - 1);
            data->rx_count++;
            
            // Forward to 4G DTU
            char send_buf[300];
            snprintf(send_buf, sizeof(send_buf), "%s\r\n", (char*)rx_buf);
            uart_write_bytes(DTU_UART_NUM, send_buf, strlen(send_buf));
            ESP_LOGI(TAG, "Forwarded to 4G DTU");
            
            // 收到消息闪烁 LED
            gpio_set_level(LED_PIN, 1);
            vTaskDelay(200 / portTICK_PERIOD_MS);
            gpio_set_level(LED_PIN, 0);
            
            // 重新进入连续接收模式
            lora_sx1268_rx_mode();
        }
        
        static int rssi_timer = 0;
        int rssi_dbm = lora_sx1268_get_rssi();
        if (rssi_dbm > -70) { // 只有极其强烈的信号才打印
            if (rssi_timer++ % 100 == 0) { // 每秒最多打印一次
                ESP_LOGI(TAG, "\xE2\x9A\xA1 RF PHYSICAL SIGNAL DETECTED! RSSI: %d dBm", rssi_dbm);
            }
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

static void tx_task(void *arg) {
    while (1) {
        tracker_data_t *data = get_tracker_data();
        if (data->lat != 0 && data->lon != 0) {
            char msg[128];
            // CSV: ID,LAT,LON,ALT,SPD,TIME,SOS
            snprintf(msg, sizeof(msg), "%s,%.5f,%.5f,%.1f,0.0,000000,0\r\n", BASE_STATION_ID, 
                     data->lat, data->lon, data->altitude);
            
            // 基站不需要用 LoRa 广播自己的位置，直接发给 4G DTU 传到网页即可
            uart_write_bytes(DTU_UART_NUM, msg, strlen(msg));
            data->tx_count++;
            ESP_LOGI(TAG, "Base Station GPS Sent: %s", msg);
        }
        
        vTaskDelay(10000 / portTICK_PERIOD_MS); // 每 10 秒更新一次基站位置
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "Starting LoRa Base Station...");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);

    wifi_web_server_init();
    lora_sx1268_init();
    dtu_uart_init(); // 初始化 4G DTU 串口

    // 因为目前只连接了 LoRa，暂时注释掉其他传感器的初始化和任务
    // i2c_master_init();
    // i2c_scanner();
    // lis2dw12_init();
    
    // 初始化基站自身的 GPS
    gps_uart_init();

    xTaskCreate(gps_task, "gps_task", 4096, NULL, 5, NULL);
    // xTaskCreate(accel_logic_task, "accel_logic_task", 4096, NULL, 5, NULL);
    
    xTaskCreate(lora_rx_task, "lora_rx_task", 4096, NULL, 5, NULL);
    xTaskCreate(tx_task, "tx_task", 4096, NULL, 5, NULL);
}

