idf_component_register(
    SRCS "src/bmi160.c"
    INCLUDE_DIRS "inc"
    PRIV_REQUIRES esp_timer
    REQUIRES driver health_data
    PRIV_INCLUDE_DIRS "."
)

