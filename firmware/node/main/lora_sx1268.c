#include "lora_sx1268.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include "freertos/semphr.h"
#include "esp_timer.h"

static const char *TAG = "SX1268";
static spi_device_handle_t spi;
static SemaphoreHandle_t spi_mutex = NULL;

static void wait_busy(void) {
    // 强制延时模式：由于找不到 BUSY 引脚，我们强制延时 5 毫秒（大于所有指令的最长处理时间）
    vTaskDelay(5 / portTICK_PERIOD_MS);
}

static void sx1268_write_cmd(uint8_t cmd, uint8_t *data, uint8_t len) {
    if (spi_mutex) xSemaphoreTake(spi_mutex, portMAX_DELAY);
    wait_busy();
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 8;
    t.tx_data[0] = cmd;
    t.flags = SPI_TRANS_USE_TXDATA;
    gpio_set_level(LORA_CS_PIN, 0);
    spi_device_polling_transmit(spi, &t);
    if(len > 0) {
        memset(&t, 0, sizeof(t));
        t.length = len * 8;
        t.tx_buffer = data;
        spi_device_polling_transmit(spi, &t);
    }
    gpio_set_level(LORA_CS_PIN, 1);
    if (spi_mutex) xSemaphoreGive(spi_mutex);
}

static void sx1268_read_cmd(uint8_t cmd, uint8_t *data, uint8_t len) {
    if (spi_mutex) xSemaphoreTake(spi_mutex, portMAX_DELAY);
    wait_busy();
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 16; 
    t.tx_data[0] = cmd;
    t.tx_data[1] = 0x00; // NOP status
    t.flags = SPI_TRANS_USE_TXDATA;
    gpio_set_level(LORA_CS_PIN, 0);
    spi_device_polling_transmit(spi, &t);
    
    if(len > 0) {
        memset(&t, 0, sizeof(t));
        t.length = len * 8;
        t.rx_buffer = data;
        spi_device_polling_transmit(spi, &t);
    }
    gpio_set_level(LORA_CS_PIN, 1);
    if (spi_mutex) xSemaphoreGive(spi_mutex);
}

static void sx1268_write_reg(uint16_t addr, uint8_t *data, uint8_t len) {
    if (spi_mutex) xSemaphoreTake(spi_mutex, portMAX_DELAY);
    wait_busy();
    uint8_t cmd[3] = {0x0D, (addr >> 8) & 0xFF, addr & 0xFF}; // Opcode, Addr MSB, Addr LSB
    gpio_set_level(LORA_CS_PIN, 0);
    spi_transaction_t t1;
    memset(&t1, 0, sizeof(t1));
    t1.length = 24;
    t1.tx_buffer = cmd;
    spi_device_polling_transmit(spi, &t1);
    
    if (len > 0) {
        spi_transaction_t t2;
        memset(&t2, 0, sizeof(t2));
        t2.length = len * 8;
        t2.tx_buffer = data;
        spi_device_polling_transmit(spi, &t2);
    }
    gpio_set_level(LORA_CS_PIN, 1);
    if (spi_mutex) xSemaphoreGive(spi_mutex);
}

static void sx1268_read_reg(uint16_t addr, uint8_t *data, uint8_t len) {
    if (spi_mutex) xSemaphoreTake(spi_mutex, portMAX_DELAY);
    wait_busy();
    uint8_t cmd[4] = {0x1D, (addr >> 8) & 0xFF, addr & 0xFF, 0x00}; // Opcode, Addr MSB, Addr LSB, NOP
    gpio_set_level(LORA_CS_PIN, 0);
    spi_transaction_t t1;
    memset(&t1, 0, sizeof(t1));
    t1.length = 32;
    t1.tx_buffer = cmd;
    spi_device_polling_transmit(spi, &t1);
    
    if(len > 0) {
        spi_transaction_t t2;
        memset(&t2, 0, sizeof(t2));
        t2.length = len * 8;
        t2.rx_buffer = data;
        spi_device_polling_transmit(spi, &t2);
    }
    gpio_set_level(LORA_CS_PIN, 1);
    if (spi_mutex) xSemaphoreGive(spi_mutex);
}

void lora_sx1268_init(void) {
    if (spi_mutex == NULL) {
        spi_mutex = xSemaphoreCreateMutex();
    }
    ESP_LOGI(TAG, "Initializing SPI for SX1268...");
    
    gpio_reset_pin(LORA_CS_PIN);
    gpio_set_direction(LORA_CS_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LORA_CS_PIN, 1);
    
    gpio_reset_pin(LORA_RST_PIN);
    gpio_set_direction(LORA_RST_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LORA_RST_PIN, 1);

    gpio_reset_pin(LORA_BUSY_PIN);
    gpio_set_direction(LORA_BUSY_PIN, GPIO_MODE_INPUT);

    gpio_reset_pin(LORA_DIO1_PIN);
    gpio_set_direction(LORA_DIO1_PIN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(LORA_DIO1_PIN, GPIO_PULLDOWN_ONLY); // 开启下拉，防止悬空假触发

    // Initialize RF Switch pins (TXEN / RXEN) for custom PCB
    gpio_reset_pin(LORA_TXEN_PIN);
    gpio_set_direction(LORA_TXEN_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LORA_TXEN_PIN, 0);

    gpio_reset_pin(LORA_RXEN_PIN);
    gpio_set_direction(LORA_RXEN_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LORA_RXEN_PIN, 0);

    spi_bus_config_t buscfg = {
        .miso_io_num = LORA_MISO_PIN,
        .mosi_io_num = LORA_MOSI_PIN,
        .sclk_io_num = LORA_SCK_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 256
    };
    
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = 2*1000*1000,
        .mode = 0,
        .spics_io_num = -1, 
        .queue_size = 7
    };
    
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &devcfg, &spi));

    // Hardware Reset
    gpio_set_level(LORA_RST_PIN, 0);
    vTaskDelay(20 / portTICK_PERIOD_MS);
    gpio_set_level(LORA_RST_PIN, 1);
    vTaskDelay(50 / portTICK_PERIOD_MS);

    // 硬件自检：读取 SX1268 内部寄存器 (SyncWord 默认应为 0x14 0x24)
    uint8_t test_reg[2] = {0, 0};
    sx1268_read_reg(0x0740, test_reg, 2);
    if (test_reg[0] == 0x00 || test_reg[0] == 0xFF) {
        ESP_LOGE(TAG, "===============================================");
        ESP_LOGE(TAG, "FATAL ERROR: SPI 无法与 SX1268 芯片通信！");
        ESP_LOGE(TAG, "读取到的寄存器值为: %02X %02X (正常应为 14 24)", test_reg[0], test_reg[1]);
        ESP_LOGE(TAG, "请立即检查以下四根 SPI 杜邦线是否接反或松动：");
        ESP_LOGE(TAG, "PB15/MOSI -> GPIO11, PB14/MISO -> GPIO13, PB13/CLK -> GPIO12, PB12/CS -> GPIO10");
        ESP_LOGE(TAG, "===============================================");
    } else {
        ESP_LOGI(TAG, "硬件自检通过！SPI 通信正常，SyncWord: %02X %02X", test_reg[0], test_reg[1]);
    }

    // Set Standby
    uint8_t standby_cfg = 0x00; // STDBY_RC
    sx1268_write_cmd(0x80, &standby_cfg, 1);

    // Set Packet Type to LoRa
    uint8_t pkt_type = 0x01;
    sx1268_write_cmd(0x8A, &pkt_type, 1);
    
    // Set RF Frequency (433MHz)
    uint8_t freq[4] = {0x1B, 0x10, 0x00, 0x00};
    sx1268_write_cmd(0x86, freq, 4);
    
    // 解除封印：拉满发射功率到最高的 +22dBm (约 158mW，距离翻倍！)
    // 注意：发射瞬间电流达 120mA，请确保电池或 LDO 供电充足
    uint8_t pa_cfg[4] = {0x04, 0x07, 0x00, 0x01}; 
    sx1268_write_cmd(0x95, pa_cfg, 4);

    // Set TX Params (+22dBm, 40us ramp)
    uint8_t tx_params[2] = {0x16, 0x02};
    sx1268_write_cmd(0x8E, tx_params, 2);
    
    // Set Modulation Params (SF12, BW125kHz(0x04), CR4/5, LDRO_ON)
    // 注意：SF11/SF12 时，Symbol 时间 > 16.38ms，必须开启 LDRO，否则接收端无法锁定信号！
    uint8_t mod_params[4] = {0x0C, 0x04, 0x01, 0x01};
    sx1268_write_cmd(0x8B, mod_params, 4);

    // Set Packet Params (Preamble 8, Explicit Header 0, PayloadLen 255, CRC On, InvertIQ Off)
    uint8_t pkt_params[6] = {0x00, 0x08, 0x00, 0xFF, 0x01, 0x00};
    sx1268_write_cmd(0x8C, pkt_params, 6);

    // 强制把 SyncWord 写入 SX1268 寄存器，保证两块板子绝对处于同一个私有网络 (0x1424)
    uint8_t sync_word[2] = {0x14, 0x24};
    sx1268_write_reg(0x0740, sync_word, 2);

    // Configure DIO and IRQ
    // 开启所有中断 (0x03FF)，以便我们在接收端能看到 Preamble / SyncWord 到底有没有通过！
    uint8_t irq_params[8] = {
        0x03, 0xFF, // IrqMask (Unmask ALL)
        0x03, 0xFF, // DIO1Mask
        0x00, 0x00, // DIO2Mask
        0x00, 0x00  // DIO3Mask
    };
    sx1268_write_cmd(0x08, irq_params, 8);

    // [CRITICAL FIX] 启用 DIO2 来自动控制板载的 PE4259 射频天线切换开关！
    // 否则天线永远只会连在接收通道上，发射的信号全部被闷在芯片里发不出去！
    uint8_t dio2_rf_switch = 0x01;
    sx1268_write_cmd(0x9D, &dio2_rf_switch, 1);

    // 强制使用 LDO 模式 (0x00)，防止因为有些模块为了省成本阉割了 DC-DC 的电感导致芯片烧毁或死机
    uint8_t reg_mode = 0x00; 
    sx1268_write_cmd(0x96, &reg_mode, 1);
    
    ESP_LOGI(TAG, "SX1268 Initialized");
}

void lora_sx1268_send(uint8_t *data, uint8_t len) {
    uint8_t standby_cfg = 0x00;
    sx1268_write_cmd(0x80, &standby_cfg, 1);
    
    uint8_t base_addr[2] = {0x00, 0x00};
    sx1268_write_cmd(0x8F, base_addr, 2);

    // WriteBuffer opcode 0x0E with offset 0x00
    if (spi_mutex) xSemaphoreTake(spi_mutex, portMAX_DELAY);
    wait_busy();
    uint8_t write_cmd[2] = {0x0E, 0x00};
    spi_transaction_t t1;
    memset(&t1, 0, sizeof(t1));
    t1.length = 16;
    t1.tx_buffer = write_cmd;
    gpio_set_level(LORA_CS_PIN, 0);
    spi_device_polling_transmit(spi, &t1);
    
    spi_transaction_t t2;
    memset(&t2, 0, sizeof(t2));
    t2.length = len * 8;
    t2.tx_buffer = data;
    spi_device_polling_transmit(spi, &t2);
    gpio_set_level(LORA_CS_PIN, 1);
    if (spi_mutex) xSemaphoreGive(spi_mutex);

    uint8_t pkt_params[6] = {0x00, 0x08, 0x00, len, 0x01, 0x00};
    sx1268_write_cmd(0x8C, pkt_params, 6);

    // 发送前先清空所有可能的残留中断
    uint8_t clear_all[2] = {0x03, 0xFF};
    sx1268_write_cmd(0x02, clear_all, 2);

    // 开启射频发射天线开关，关闭接收开关！(Crucial for Custom PCB)
    gpio_set_level(LORA_RXEN_PIN, 0);
    gpio_set_level(LORA_TXEN_PIN, 1);

    // Set TX mode (Single TX)
    uint8_t tx_timeout[3] = {0x00, 0x00, 0x00};
    sx1268_write_cmd(0x83, tx_timeout, 3);
    
    int64_t start_time = esp_timer_get_time();
    while(1) {
        uint8_t irq[2];
        sx1268_read_cmd(0x12, irq, 2);
        if (irq[1] & 0x01) { // 成功读到芯片内部的 TxDone 标志！
            break;
        }
        if (esp_timer_get_time() - start_time > 4000000) { // 4 seconds for SF12
            ESP_LOGE(TAG, "TX TIMEOUT! Chip failed to transmit!");
            break;
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
    
    int duration_ms = (int)((esp_timer_get_time() - start_time) / 1000);
    ESP_LOGI(TAG, "\xE2\x9C\x85 TX completed in %d ms", duration_ms);

    // 发射完成后关闭发射开关，保护功放芯片
    gpio_set_level(LORA_TXEN_PIN, 0);

    sx1268_write_cmd(0x02, clear_all, 2);
}

void lora_sx1268_rx_mode(void) {
    uint8_t standby_cfg = 0x00;
    sx1268_write_cmd(0x80, &standby_cfg, 1);

    uint8_t base_addr[2] = {0x00, 0x00};
    sx1268_write_cmd(0x8F, base_addr, 2);

    // 每次进入 RX 模式前，将 PayloadLength 恢复为最大值 255，确保能接收任何长度的数据包
    uint8_t pkt_params[6] = {
        0x00, 0x08, // Preamble length: 8
        0x00,       // Explicit header
        0xFF,       // Payload length: 255
        0x01,       // CRC ON
        0x00        // Standard IQ
    };
    sx1268_write_cmd(0x8C, pkt_params, 6);

    uint8_t clear_all[2] = {0x03, 0xFF};
    sx1268_write_cmd(0x02, clear_all, 2);

    // 开启射频接收天线开关，关闭发射开关！(Crucial for Custom PCB)
    gpio_set_level(LORA_TXEN_PIN, 0);
    gpio_set_level(LORA_RXEN_PIN, 1);

    // Set RX mode (Continuous RX)
    uint8_t rx_timeout[3] = {0xFF, 0xFF, 0xFF};
    sx1268_write_cmd(0x82, rx_timeout, 3);
}

bool lora_sx1268_receive(uint8_t *out_data, uint8_t *out_len) {
    // 彻底无视外部的 DIO1 引脚，直接通过 SPI 读取芯片最核心的 IRQ 寄存器！
    uint8_t irq[2];
    sx1268_read_cmd(0x12, irq, 2);

    if(irq[1] & 0x60) {
        ESP_LOGE("SX1268", "\xE2\x9D\x8C Packet corrupted! HeaderErr or CrcErr! Dropping...");
        uint8_t clear_irq[2] = {0x03, 0xFF};
        sx1268_write_cmd(0x02, clear_irq, 2);
        // [核心修复] 规避 SX1268 硬件 Bug：收到乱码包后强制重启接收机，防止永远死机
        lora_sx1268_rx_mode();
    } else if(irq[1] & 0x02) { // 成功读到芯片内部的 RxDone 标志！
        uint8_t rx_info[2];
        sx1268_read_cmd(0x13, rx_info, 2); 
        *out_len = rx_info[0];
        
        if (spi_mutex) xSemaphoreTake(spi_mutex, portMAX_DELAY);
        wait_busy();
        spi_transaction_t t;
        memset(&t, 0, sizeof(t));
        t.length = 24;
        t.tx_data[0] = 0x1E; 
        t.tx_data[1] = rx_info[1]; 
        t.tx_data[2] = 0x00; 
        t.flags = SPI_TRANS_USE_TXDATA;
        gpio_set_level(LORA_CS_PIN, 0);
        spi_device_polling_transmit(spi, &t);
        
        memset(&t, 0, sizeof(t));
        t.length = (*out_len) * 8;
        t.rx_buffer = out_data;
        spi_device_polling_transmit(spi, &t);
        gpio_set_level(LORA_CS_PIN, 1);
        if (spi_mutex) xSemaphoreGive(spi_mutex);
        
        uint8_t clear_irq[2] = {0x03, 0xFF};
        sx1268_write_cmd(0x02, clear_irq, 2);
        return true;
    }
    
    return false;
}

int lora_sx1268_get_rssi(void) {
    uint8_t rssi_raw;
    sx1268_read_cmd(0x15, &rssi_raw, 1);
    return -(rssi_raw / 2);
}
