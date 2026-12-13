#ifndef SPI_BUS_H
#define SPI_BUS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Cấu hình chuẩn theo schematic của bạn
#define LCD_PIN_CLK  18  // SCL
#define LCD_PIN_MOSI 23  // SDA
#define LCD_PIN_RST  15  // RESET
#define LCD_PIN_DC   19  // DC
#define LCD_PIN_CS   5   // CS
#define LCD_PIN_BLK  13  // BLK (Backlight)

void spi_bus_init(void);
void spi_bus_write_bytes(const uint8_t *data, size_t len);
void spi_bus_set_dc(bool high);
void spi_bus_set_rst(bool high);
void spi_bus_set_bl(bool high);

#endif