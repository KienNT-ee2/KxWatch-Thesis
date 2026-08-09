idf_component_register(
    SRCS "src/bmi160_step_service.c"
    INCLUDE_DIRS "inc"
    PRIV_REQUIRES esp_timer BMI160
    REQUIRES driver health_data
    PRIV_INCLUDE_DIRS "."  
)
