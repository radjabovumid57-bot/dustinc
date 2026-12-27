/* Plain-number wrappers around ESP-IDF, callable from dustinc.
   Functions returning int32_t give 0 (ESP_OK) on success unless noted. */
#pragma once
#include <stdint.h>

int32_t hal_gpio_output(int32_t pin);
int32_t hal_gpio_input(int32_t pin, int32_t pull_up);
int32_t hal_gpio_write(int32_t pin, int32_t level);
int32_t hal_gpio_read(int32_t pin);

void hal_sleep_ms(uint32_t ms);
int64_t hal_micros(void);

int32_t hal_uart_open(int32_t port, int32_t tx, int32_t rx, int32_t baud);
int32_t hal_uart_write_byte(int32_t port, uint8_t value);
int32_t hal_uart_write_text(int32_t port, const char* text); /* bytes written or -1 */
int32_t hal_uart_read_byte(int32_t port, uint32_t timeout_ms); /* byte or -1 */

int32_t hal_i2c_open(int32_t sda, int32_t scl, int32_t hz);
int32_t hal_i2c_probe(int32_t address);
int32_t hal_i2c_write_register(int32_t address, uint8_t reg, uint8_t value);
int32_t hal_i2c_read_register(int32_t address, uint8_t reg); /* byte or -1 */

int32_t hal_spi_open(int32_t mosi, int32_t miso, int32_t sclk, int32_t cs, int32_t hz);
int32_t hal_spi_transfer_byte(uint8_t value); /* byte received or -1 */
