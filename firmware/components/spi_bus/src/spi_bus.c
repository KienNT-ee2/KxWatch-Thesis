#include "spi_bus.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"

static spi_device_handle_t spi_device;

void spi_bus_init(void) {
    // 1. Cấu hình các chân điều khiển IO tự do (DC, RST, BLK)
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LCD_PIN_DC) | (1ULL << LCD_PIN_RST) | (1ULL << LCD_PIN_BLK),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);

    // Bật đèn nền ngay từ đầu
    gpio_set_level(LCD_PIN_BLK, 1);

    // 2. Định nghĩa cấu hình bus SPI (Chuyển sang dùng SPI3_HOST / VSPI)
    spi_bus_config_t buscfg = {
        .miso_io_num = -1,
        .mosi_io_num = LCD_PIN_MOSI,
        .sclk_io_num = LCD_PIN_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 240 * 240 * 2
    };
    
    // Khởi tạo với SPI3_HOST (VSPI)
    spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO);

    // 3. Cấu hình thiết bị LCD trên bus
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = 40 * 1000 * 1000, // 40 MHz
        .mode = 0,
        .spics_io_num = LCD_PIN_CS, // Phần cứng tự kéo CS thấp khi truyền
        .queue_size = 7,
    };
    
    spi_bus_add_device(SPI3_HOST, &devcfg, &spi_device);
}

void spi_bus_write_bytes(const uint8_t *data, size_t len) {
    if (len == 0) return;
    spi_transaction_t transaction = {
        .length = len * 8,
        .tx_buffer = data,
        .user = NULL
    };
    spi_device_transmit(spi_device, &transaction);
}

void spi_bus_set_dc(bool high)  { gpio_set_level(LCD_PIN_DC, high ? 1 : 0); }
void spi_bus_set_rst(bool high) { gpio_set_level(LCD_PIN_RST, high ? 1 : 0); }
void spi_bus_set_bl(bool high)  { gpio_set_level(LCD_PIN_BLK, high ? 1 : 0); }