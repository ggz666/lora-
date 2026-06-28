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

static const char *TAG = "TRACKER_NODE";

#define LED_PIN 38 // 默认使用 GPIO 38 (如果板子不同，请修改)


// --- GPS UART Configuration ---
#define GPS_UART_NUM      UART_NUM_1
#define GPS_TX_PIN        17  // ESP32 TX (Connects to GPS RX)
#define GPS_RX_PIN        18  // ESP32 RX (Connects to GPS TX)
#define GPS_BAUD_RATE     9600
#define BUF_SIZE          1024

// --- Accelerometer I2C Configuration ---
#define I2C_MASTER_NUM    I2C_NUM_0
#define I2C_SDA_PIN       4   // Connected to LIS2DW12 MISO (SDA)
#define I2C_SCL_PIN       5   // Connected to LIS2DW12 SCK (SCL)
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
            data->lat = atof(lat_str);
            data->lat_dir = lat_dir;
            data->lon = atof(lon_str);
            data->lon_dir = lon_dir;
            data->altitude = atof(alt_str);
            
            // 每隔 10 秒发送一次 GPS 坐标
            static int64_t last_tx = 0;
            if ((esp_timer_get_time() / 1000) - last_tx > 10000) {
                char msg[64];
                snprintf(msg, sizeof(msg), "GPS:%f,%f", data->lat, data->lon);
                strncpy(data->last_tx_msg, msg, sizeof(data->last_tx_msg) - 1);
                lora_sx1268_send((uint8_t*)msg, strlen(msg));
                lora_sx1268_rx_mode(); // 发送完切回接收
                data->tx_count++;
                last_tx = esp_timer_get_time() / 1000;
            }
        }
    }
}

static void gps_task(void *arg) {
    uint8_t *data = (uint8_t *) malloc(BUF_SIZE);
    char line_buf[256];
    int line_len = 0;
    
    while (1) {
        int len = uart_read_bytes(GPS_UART_NUM, data, BUF_SIZE - 1, 1000 / portTICK_PERIOD_MS);
        if (len > 0) {
            for (int i = 0; i < len; i++) {
                if (data[i] == '\n') {
                    line_buf[line_len] = '\0';
                    // Optional: trim \r
                    if (line_len > 0 && line_buf[line_len-1] == '\r') {
                        line_buf[line_len-1] = '\0';
                    }
                    parse_nmea_sentence(line_buf);
                    line_len = 0;
                } else {
                    if (line_len < sizeof(line_buf) - 1) {
                        line_buf[line_len++] = data[i];
                    }
                }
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
            print_counter = 0;
        }

        float diff_x = fabs(x - last_x);
        float diff_y = fabs(y - last_y);
        float diff_z = fabs(z - last_z);
        float diff_total = diff_x + diff_y + diff_z;
        
        last_x = x; last_y = y; last_z = z;

        if (diff_total > SHOCK_THRESHOLD) {
            if (!is_shocked) {
                ESP_LOGW(TAG, "Severe fluctuation detected! Start monitoring for immobility...");
                is_shocked = true;
            }
            shock_time = esp_timer_get_time() / 1000; // ms
        }

        if (is_shocked) {
            if (diff_total < IMMOBILE_THRESHOLD) {
                int64_t current_time = esp_timer_get_time() / 1000;
                if ((current_time - shock_time) > IMMOBILE_TIME_MS) {
                    ESP_LOGE(TAG, "ALERT! Device immobile for 30s after shock! Sending SOS to port!");
                    char sos_msg[] = "SOS! SOS! IMMOBILE DETECTED!";
                    strncpy(get_tracker_data()->last_tx_msg, sos_msg, sizeof(get_tracker_data()->last_tx_msg) - 1);
                    lora_sx1268_send((uint8_t*)sos_msg, strlen(sos_msg));
                    lora_sx1268_rx_mode(); // 发送完切回接收
                    get_tracker_data()->tx_count++;
                    is_shocked = false; // Reset after alert
                }
            } else {
                // Device moved, cancel alert logic
                ESP_LOGI(TAG, "Movement detected, cancelling alert.");
                is_shocked = false;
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
            data->rx_count++;
            
            // 收到消息闪烁 LED
            gpio_set_level(LED_PIN, 1);
            vTaskDelay(200 / portTICK_PERIOD_MS);
            gpio_set_level(LED_PIN, 0);
            
            // 重新进入连续接收模式
            lora_sx1268_rx_mode();
        }
        
        static int rssi_timer = 0;
        int rssi_dbm = lora_sx1268_get_rssi();
        if (rssi_dbm > -100) { // 只要周围有强烈的物理信号（哪怕格式不对），立刻报警！
            if (rssi_timer++ % 10 == 0) { // 防止瞬间刷屏
                ESP_LOGI(TAG, "\xE2\x9A\xA1 RF PHYSICAL SIGNAL DETECTED! RSSI: %d dBm", rssi_dbm);
            }
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "Starting Tracker Node...");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);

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
}
