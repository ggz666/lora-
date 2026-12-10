#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Pin definitions
#define LORA_CS_PIN    9
#define LORA_MOSI_PIN  10
#define LORA_MISO_PIN  11
#define LORA_SCK_PIN   12
#define LORA_DIO1_PIN  15
#define LORA_BUSY_PIN  14
#define LORA_RST_PIN   48
#define LORA_TXEN_PIN  47
#define LORA_RXEN_PIN  13

void lora_sx1268_init(void);
void lora_sx1268_send(uint8_t *data, uint8_t len);
bool lora_sx1268_receive(uint8_t *out_data, uint8_t *out_len);
void lora_sx1268_rx_mode(void);
int lora_sx1268_get_rssi(void);
void lora_sx1268_clear_irq(void);

#ifdef __cplusplus
}
#endif
