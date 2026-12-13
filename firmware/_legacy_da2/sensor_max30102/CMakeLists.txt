idf_component_register(
    SRCS "Vendor/driver_max30102.c" "max30102_hal.c" "src/max30102_algorithm.c" "src/max30102_service.c"
    INCLUDE_DIRS "inc" "Vendor" "."
    PRIV_REQUIRES esp_timer
    REQUIRES driver i2c_bus health_data
)