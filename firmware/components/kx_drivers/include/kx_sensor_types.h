#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KX_ACC_SAMPLE_RATE_HZ   25U
#define KX_PPG_SAMPLE_RATE_HZ   50U
#define KX_MAX_BATCH_SAMPLES    32U

typedef struct {
    float ax_g;
    float ay_g;
    float az_g;
} kx_acc_sample_t;

typedef struct {
    uint32_t red;
    uint32_t ir;
} kx_ppg_sample_t;

typedef enum {
    KX_BATCH_ACC = 0,
    KX_BATCH_PPG = 1,
    KX_BATCH_TEMP = 2,
} kx_sensor_batch_type_t;

typedef struct {
    kx_sensor_batch_type_t type;
    int64_t timestamp_us; /* Monotonic esp_timer_get_time() */
    uint16_t count;       /* Number of valid samples in acc[] or ppg[], or 1 for temp */
    union {
        kx_acc_sample_t acc[KX_MAX_BATCH_SAMPLES];
        kx_ppg_sample_t ppg[KX_MAX_BATCH_SAMPLES];
        float temp_c;
    } data;
} kx_sensor_batch_t;

#ifdef __cplusplus
}
#endif
