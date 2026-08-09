#ifndef MAX30102_ALGORITHM_H
#define MAX30102_ALGORITHM_H

/**
 * @file  max30102_algorithm.h
 * @brief SpO2 / Heart-Rate algorithm for MAX30102 (RF version, ported to pure C)
 */

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ─── Hằng số cấu hình thuật toán RF ────────────────────────────────────── */

#define ALGO_FS 25       // Sampling frequency (Hz)
#define ALGO_ST 4        // Sampling time (s)
#define ALGO_BUFFER_SIZE (ALGO_FS * ALGO_ST) // 100 samples

#define ALGO_FS60 (ALGO_FS * 60)
#define ALGO_MAX_HR 180
#define ALGO_MIN_HR 40
#define ALGO_LOWEST_PERIOD (ALGO_FS60 / ALGO_MAX_HR)
#define ALGO_HIGHEST_PERIOD (ALGO_FS60 / ALGO_MIN_HR)

/* ─── Kiểu trả về ───────────────────────────────────────────────────────── */

/**
 * @brief Kết quả thuật toán sau một window.
 */
typedef struct
{
    uint8_t spo2;       /**< SpO2 (%) */
    uint8_t heart_rate; /**< Nhịp tim (bpm) */
    uint8_t confidence; /**< 0..100, thang đo độ tin cậy */
    float r_ratio;      /**< AC_red/DC_red ÷ AC_ir/DC_ir, dùng debug */
} algo_result_t;

/* ─── API công khai ──────────────────────────────────────────────────────── */

/**
 * @brief  Tính SpO2 và Heart Rate từ một window 4 s (100 mẫu).
 *
 * @param[in]  raw_red   Con trỏ tới mảng [ALGO_BUFFER_SIZE] mẫu RED.
 * @param[in]  raw_ir    Con trỏ tới mảng [ALGO_BUFFER_SIZE] mẫu IR.
 * @param[out] result    Kết quả được ghi vào đây.
 */
void algo_calculate(const uint32_t *raw_red, const uint32_t *raw_ir, algo_result_t *result);

#ifdef __cplusplus
}
#endif

#endif /* MAX30102_ALGORITHM_H */