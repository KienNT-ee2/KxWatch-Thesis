#include "max30102_algorithm.h"
#include <math.h>

static const float sum_X2 = 83325.0f; // For ST=4, FS=25
static const float min_autocorrelation_ratio = 0.3f; // Khôi phục mức 0.3 để tránh nhận diện nhiễu
static const float min_pearson_correlation = 0.5f; // Khôi phục mức 0.5 để bắt buộc tín hiệu Red/IR phải tương đồng
static const float mean_X = (float)(ALGO_BUFFER_SIZE - 1) / 2.0f;

static float rf_linear_regression_beta(float *pn_x, float xmean, float sum_x2)
{
    float x, beta, *pn_ptr;
    beta = 0.0f;
    for (x = -xmean, pn_ptr = pn_x; x <= xmean; ++x, ++pn_ptr)
    {
        beta += x * (*pn_ptr);
    }
    return beta / sum_x2;
}

static float rf_autocorrelation(float *pn_x, int32_t n_size, int32_t n_lag)
{
    int16_t i, n_temp = n_size - n_lag;
    float sum = 0.0f, *pn_ptr;
    if (n_temp <= 0) return sum;
    for (i = 0, pn_ptr = pn_x; i < n_temp; ++i, ++pn_ptr)
    {
        sum += (*pn_ptr) * (*(pn_ptr + n_lag));
    }
    return sum / n_temp;
}

static void rf_initialize_periodicity_search(float *pn_x, int32_t n_size, int32_t *p_last_periodicity, int32_t n_max_distance, float min_aut_ratio, float aut_lag0)
{
    int32_t n_lag;
    float aut, aut_right;
    n_lag = *p_last_periodicity;
    aut_right = aut = rf_autocorrelation(pn_x, n_size, n_lag);
    
    if (aut / aut_lag0 >= min_aut_ratio)
    {
        do {
            aut = aut_right;
            n_lag += 2;
            aut_right = rf_autocorrelation(pn_x, n_size, n_lag);
        } while (aut_right / aut_lag0 >= min_aut_ratio && aut_right < aut && n_lag <= n_max_distance);
        
        if (n_lag > n_max_distance) {
            *p_last_periodicity = 0;
            return;
        }
        aut = aut_right;
    }
    
    do {
        aut = aut_right;
        n_lag += 2;
        aut_right = rf_autocorrelation(pn_x, n_size, n_lag);
    } while (aut_right / aut_lag0 < min_aut_ratio && n_lag <= n_max_distance);
    
    if (n_lag > n_max_distance) {
        *p_last_periodicity = 0;
    } else {
        *p_last_periodicity = n_lag;
    }
}

static void rf_signal_periodicity(float *pn_x, int32_t n_size, int32_t *p_last_periodicity, int32_t n_min_distance, int32_t n_max_distance, float min_aut_ratio, float aut_lag0, float *ratio)
{
    int32_t n_lag;
    float aut, aut_left, aut_right, aut_save;
    bool left_limit_reached = false;
    
    n_lag = *p_last_periodicity;
    aut_save = aut = rf_autocorrelation(pn_x, n_size, n_lag);
    
    aut_left = aut;
    do {
        aut = aut_left;
        n_lag--;
        aut_left = rf_autocorrelation(pn_x, n_size, n_lag);
    } while (aut_left > aut && n_lag >= n_min_distance);
    
    if (n_lag < n_min_distance) {
        left_limit_reached = true;
        n_lag = *p_last_periodicity;
        aut = aut_save;
    } else {
        n_lag++;
    }
    
    if (n_lag == *p_last_periodicity) {
        aut_right = aut;
        do {
            aut = aut_right;
            n_lag++;
            aut_right = rf_autocorrelation(pn_x, n_size, n_lag);
        } while (aut_right > aut && n_lag <= n_max_distance);
        
        if (n_lag > n_max_distance) n_lag = 0;
        else n_lag--;
        
        if (n_lag == *p_last_periodicity && left_limit_reached) n_lag = 0;
    }
    
    *ratio = aut / aut_lag0;
    if (*ratio < min_aut_ratio) n_lag = 0;
    *p_last_periodicity = n_lag;
}

static float rf_rms(float *pn_x, int32_t n_size, float *sumsq)
{
    int16_t i;
    float r, *pn_ptr;
    (*sumsq) = 0.0f;
    for (i = 0, pn_ptr = pn_x; i < n_size; ++i, ++pn_ptr) {
        r = (*pn_ptr);
        (*sumsq) += r * r;
    }
    (*sumsq) /= n_size;
    return sqrtf(*sumsq);
}

static float rf_Pcorrelation(float *pn_x, float *pn_y, int32_t n_size)
{
    int16_t i;
    float r, *x_ptr, *y_ptr;
    r = 0.0f;
    for (i = 0, x_ptr = pn_x, y_ptr = pn_y; i < n_size; ++i, ++x_ptr, ++y_ptr) {
        r += (*x_ptr) * (*y_ptr);
    }
    r /= n_size;
    return r;
}

static void rf_heart_rate_and_oxygen_saturation(const uint32_t *pun_ir_buffer, int32_t n_ir_buffer_length, const uint32_t *pun_red_buffer, float *pn_spo2, int8_t *pch_spo2_valid, 
                int32_t *pn_heart_rate, int8_t *pch_hr_valid, float *ratio, float *correl)
{
    int32_t k;  
    static int32_t n_last_peak_interval = ALGO_LOWEST_PERIOD;
    float f_ir_mean, f_red_mean, f_ir_sumsq, f_red_sumsq;
    float f_y_ac, f_x_ac, xy_ratio;
    float beta_ir, beta_red, x;
    float an_x[ALGO_BUFFER_SIZE], *ptr_x; //ir
    float an_y[ALGO_BUFFER_SIZE], *ptr_y; //red

    f_ir_mean = 0.0f; 
    f_red_mean = 0.0f;
    for (k = 0; k < n_ir_buffer_length; ++k) {
        f_ir_mean += pun_ir_buffer[k];
        f_red_mean += pun_red_buffer[k];
    }
    f_ir_mean = f_ir_mean / n_ir_buffer_length;
    f_red_mean = f_red_mean / n_ir_buffer_length;
    
    for (k = 0, ptr_x = an_x, ptr_y = an_y; k < n_ir_buffer_length; ++k, ++ptr_x, ++ptr_y) {
        *ptr_x = pun_ir_buffer[k] - f_ir_mean;
        *ptr_y = pun_red_buffer[k] - f_red_mean;
    }

    beta_ir = rf_linear_regression_beta(an_x, mean_X, sum_X2);
    beta_red = rf_linear_regression_beta(an_y, mean_X, sum_X2);
    for(k = 0, x = -mean_X, ptr_x = an_x, ptr_y = an_y; k < n_ir_buffer_length; ++k, ++x, ++ptr_x, ++ptr_y) {
        *ptr_x -= beta_ir * x;
        *ptr_y -= beta_red * x;
    }
    
    // Áp dụng bộ lọc Moving Average (3-point) để làm mượt tín hiệu AC, giảm nhiễu tần số cao (giúp cho cổ tay)
    for (k = 0; k < n_ir_buffer_length - 2; ++k) {
        an_x[k] = (an_x[k] + an_x[k+1] + an_x[k+2]) / 3.0f;
        an_y[k] = (an_y[k] + an_y[k+1] + an_y[k+2]) / 3.0f;
    }
    an_x[n_ir_buffer_length - 2] = (an_x[n_ir_buffer_length - 2] + an_x[n_ir_buffer_length - 1]) / 2.0f;
    an_y[n_ir_buffer_length - 2] = (an_y[n_ir_buffer_length - 2] + an_y[n_ir_buffer_length - 1]) / 2.0f;
    
    f_y_ac = rf_rms(an_y, n_ir_buffer_length, &f_red_sumsq);
    f_x_ac = rf_rms(an_x, n_ir_buffer_length, &f_ir_sumsq);

    *correl = rf_Pcorrelation(an_x, an_y, n_ir_buffer_length) / sqrtf(f_red_sumsq * f_ir_sumsq);

    if(*correl >= min_pearson_correlation) {
        if(ALGO_LOWEST_PERIOD == n_last_peak_interval) 
            rf_initialize_periodicity_search(an_x, ALGO_BUFFER_SIZE, &n_last_peak_interval, ALGO_HIGHEST_PERIOD, min_autocorrelation_ratio, f_ir_sumsq);
        
        if(n_last_peak_interval != 0)
            rf_signal_periodicity(an_x, ALGO_BUFFER_SIZE, &n_last_peak_interval, ALGO_LOWEST_PERIOD, ALGO_HIGHEST_PERIOD, min_autocorrelation_ratio, f_ir_sumsq, ratio);
    } else {
        n_last_peak_interval = 0;
    }

    if(n_last_peak_interval != 0) {
        *pn_heart_rate = (int32_t)(ALGO_FS60 / n_last_peak_interval);
        *pch_hr_valid  = 1;
    } else {
        n_last_peak_interval = ALGO_LOWEST_PERIOD;
        *pn_heart_rate = 0; 
        *pch_hr_valid  = 0;
        *pn_spo2 =  0; 
        *pch_spo2_valid  = 0; 
        return;
    }

    xy_ratio = (f_y_ac * f_ir_mean) / (f_x_ac * f_red_mean);  
    if(xy_ratio > 0.02f && xy_ratio < 1.84f) { 
        *pn_spo2 = (-45.060f * xy_ratio + 30.354f) * xy_ratio + 94.845f;
        
        // Từ chối các kết quả phi sinh lý (VD: do nhiễu sinh ra 46%)
        if (*pn_spo2 < 85.0f || *pn_spo2 > 100.0f) {
            *pn_spo2 = 0;
            *pch_spo2_valid = 0;
        } else {
            *pch_spo2_valid = 1;
        }
    } else {
        *pn_spo2 =  0; 
        *pch_spo2_valid  = 0; 
    }
}

void algo_calculate(const uint32_t *raw_red, const uint32_t *raw_ir, algo_result_t *result)
{
    float spo2_f = 0.0f;
    int8_t spo2_valid = 0;
    int32_t hr = 0;
    int8_t hr_valid = 0;
    float ratio = 0.0f;
    float correl = 0.0f;

    rf_heart_rate_and_oxygen_saturation(
        raw_ir, ALGO_BUFFER_SIZE, raw_red, 
        &spo2_f, &spo2_valid,
        &hr, &hr_valid,
        &ratio, &correl
    );

    result->spo2 = (spo2_valid && spo2_f > 0.0f) ? (uint8_t)(spo2_f + 0.5f) : 0;
    result->heart_rate = (hr_valid && hr > 0) ? (uint8_t)hr : 0;
    result->r_ratio = ratio;
    
    // Đánh giá độ tin cậy dựa trên Tương quan Pearson và SpO2 Valid
    if (!hr_valid || !spo2_valid) {
        result->confidence = 0;
    } else if (correl >= 0.9f) {
        result->confidence = 100;
    } else if (correl >= min_pearson_correlation) {
        result->confidence = 50;
    } else {
        result->confidence = 0;
    }
}