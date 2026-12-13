idf_component_register(
    SRCS "src/spi_bus.c"
    INCLUDE_DIRS "inc"  "."
    PRIV_REQUIRES esp_timer
    REQUIRES driver health_data
)