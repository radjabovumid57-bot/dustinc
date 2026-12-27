#include "dust_hal.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TIMEOUT_MS 100

int32_t hal_gpio_output(int32_t pin) {
    esp_err_t error = gpio_reset_pin(pin);
    /* input too, so that hal_gpio_read sees the level that was written */
    return error ? error : gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT);
}

int32_t hal_gpio_input(int32_t pin, int32_t pull_up) {
    esp_err_t error = gpio_reset_pin(pin);
    if (!error) error = gpio_set_direction(pin, GPIO_MODE_INPUT);
    if (!error) error = gpio_set_pull_mode(pin, pull_up ? GPIO_PULLUP_ONLY : GPIO_FLOATING);
    return error;
}

int32_t hal_gpio_write(int32_t pin, int32_t level) { return gpio_set_level(pin, level != 0); }
int32_t hal_gpio_read(int32_t pin) { return gpio_get_level(pin); }

void hal_sleep_ms(uint32_t ms) {
    TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ms && !ticks ? 1 : ticks);
}
int64_t hal_micros(void) { return esp_timer_get_time(); }

int32_t hal_uart_open(int32_t port, int32_t tx, int32_t rx, int32_t baud) {
    const uart_config_t config = {
        .baud_rate = baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t error = uart_driver_install(port, 512, 0, 0, NULL, 0);
    if (!error) error = uart_param_config(port, &config);
    if (!error) error = uart_set_pin(port, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    return error;
}

int32_t hal_uart_write_byte(int32_t port, uint8_t value) {
    return uart_write_bytes(port, &value, 1) == 1 ? 0 : -1;
}
int32_t hal_uart_write_text(int32_t port, const char* text) {
    return uart_write_bytes(port, text, strlen(text));
}
int32_t hal_uart_read_byte(int32_t port, uint32_t timeout_ms) {
    uint8_t value = 0;
    return uart_read_bytes(port, &value, 1, pdMS_TO_TICKS(timeout_ms)) == 1 ? value : -1;
}

static i2c_master_bus_handle_t bus;
static int32_t bus_hz;

int32_t hal_i2c_open(int32_t sda, int32_t scl, int32_t hz) {
    const i2c_master_bus_config_t config = {
        .i2c_port = -1,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    bus_hz = hz;
    return i2c_new_master_bus(&config, &bus);
}

int32_t hal_i2c_probe(int32_t address) { return i2c_master_probe(bus, address, TIMEOUT_MS); }

/* Writes `out`, then reads `in` if it is not NULL. */
static esp_err_t transfer(int32_t address, const uint8_t* out, size_t out_size, uint8_t* in) {
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = bus_hz,
    };
    i2c_master_dev_handle_t device;
    esp_err_t error = i2c_master_bus_add_device(bus, &config, &device);
    if (error) return error;
    error = in ? i2c_master_transmit_receive(device, out, out_size, in, 1, TIMEOUT_MS)
               : i2c_master_transmit(device, out, out_size, TIMEOUT_MS);
    i2c_master_bus_rm_device(device);
    return error;
}

int32_t hal_i2c_write_register(int32_t address, uint8_t reg, uint8_t value) {
    const uint8_t data[2] = {reg, value};
    return transfer(address, data, sizeof data, NULL);
}
int32_t hal_i2c_read_register(int32_t address, uint8_t reg) {
    uint8_t value = 0;
    return transfer(address, &reg, 1, &value) ? -1 : value;
}

static spi_device_handle_t spi;

int32_t hal_spi_open(int32_t mosi, int32_t miso, int32_t sclk, int32_t cs, int32_t hz) {
    const spi_bus_config_t config = {
        .mosi_io_num = mosi,
        .miso_io_num = miso,
        .sclk_io_num = sclk,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    const spi_device_interface_config_t device = {
        .clock_speed_hz = hz,
        .mode = 0,
        .spics_io_num = cs,
        .queue_size = 1,
    };
    esp_err_t error = spi_bus_initialize(SPI2_HOST, &config, SPI_DMA_DISABLED);
    return error ? error : spi_bus_add_device(SPI2_HOST, &device, &spi);
}

int32_t hal_spi_transfer_byte(uint8_t value) {
    spi_transaction_t t = {
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
        .length = 8,
        .tx_data = {value},
    };
    return spi_device_transmit(spi, &t) ? -1 : t.rx_data[0];
}
