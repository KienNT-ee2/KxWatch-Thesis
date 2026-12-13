#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "kx_dsp.h"
#include "kx_protocol.h"
#include "kx_sleep_algo.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void test_protocol_and_crc(void) {
    /* Standard CRC-16/CCITT-FALSE check value for "123456789" is 0x29B1 */
    const uint8_t vec[] = "123456789";
    uint16_t crc = kx_crc16_ccitt_false(vec, 9);
    assert(crc == 0x29B1U);

    assert(sizeof(kx_session_header_t) == 32);
    assert(sizeof(kx_epoch_record_t) == 32);
    assert(sizeof(kx_alert_packet_t) == 24);
    assert(sizeof(kx_raw_calib_frame_t) == 20);

    kx_session_header_t hdr;
    kx_session_header_init(&hdr, 0xAABBCCDDUL, 1795820400UL, 1795820400UL,
                           KX_TRIG_HOTKEY, 92, KX_HDR_FLAG_TIME_UNSYNCED);
    assert(kx_session_header_verify(&hdr));
    hdr.battery_start_pct = 10; /* Corrupt without recomputing CRC */
    assert(!kx_session_header_verify(&hdr));

    kx_alert_packet_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.magic = KX_MAGIC_SESSION;
    pkt.proto_ver = KX_PROTO_VERSION;
    pkt.msg_type = KX_MSG_ALERT;
    pkt.alert_type = KX_ALERT_SOS_BUTTON;
    pkt.severity = 2;
    kx_alert_packet_finalize_crc(&pkt);
    assert(kx_alert_packet_verify(&pkt));

    printf("[PASS] test_protocol_and_crc (sizes 32/32/24/20, CRC-16=0x%04X)\n", crc);
}

static void test_dsp_and_sleep_algo(void) {
    kx_dsp_epoch_ctx_t dsp;
    kx_sleep_algo_ctx_t algo;
    kx_dsp_epoch_init(&dsp);
    kx_sleep_algo_init(&algo);

    /* Simulate 30s of quiet SLEEP: 25Hz ACC (still, tilted ~30 deg), 50Hz PPG (~60 bpm, SpO2 ~98%), Temp 34.25 C */
    double phase = 0.0;
    for (int i = 0; i < 750; i++) {
        float ax = 0.866f, ay = 0.0f, az = 0.500f; /* ||a|| = 1.0g, Z-angle = +30 deg */
        kx_dsp_feed_acc(&dsp, ax, ay, az, false);
    }
    for (int i = 0; i < 1500; i++) {
        double t = (double)i / 50.0;
        double hr = 60.0 + 4.0 * sin(2.0 * M_PI * 0.22 * t);
        phase += 2.0 * M_PI * (hr / 60.0) / 50.0;
        double pulse = pow(0.5 * (1.0 + sin(phase)), 3.0) - 0.35;
        double r_ratio = (110.0 - 98.0) / 25.0;
        uint32_t ir  = (uint32_t)(95000.0 + 1500.0 * pulse);
        uint32_t red = (uint32_t)(85000.0 + 1500.0 * (85000.0 / 95000.0) * r_ratio * pulse);
        kx_dsp_feed_ppg(&dsp, red, ir, false);
    }
    kx_dsp_feed_temp(&dsp, 34.25f);

    kx_epoch_record_t sleep_rec;
    kx_dsp_finalize_epoch(&dsp, 1795820400UL, true, &sleep_rec);
    uint8_t p_sleep = kx_sleep_algo_predict_epoch(&algo, &sleep_rec);

    assert(kx_epoch_record_verify(&sleep_rec));
    assert((sleep_rec.flags & KX_FLAG_WEARING) != 0);
    assert((sleep_rec.flags & KX_FLAG_HR_VALID) != 0);
    assert((sleep_rec.flags & KX_FLAG_SPO2_VALID) != 0);
    assert((sleep_rec.flags & KX_FLAG_TEMP_VALID) != 0);
    assert((sleep_rec.flags & KX_FLAG_EDGE_PRED_VALID) != 0);
    assert(sleep_rec.hr_mean_x10 >= 550 && sleep_rec.hr_mean_x10 <= 650);
    assert(sleep_rec.spo2_mean_x10 >= 950 && sleep_rec.spo2_mean_x10 <= 1000);
    assert(sleep_rec.temp_c_x100 == 3425);
    assert(sleep_rec.acc_z_angle_x10 >= 285 && sleep_rec.acc_z_angle_x10 <= 315);
    assert(sleep_rec.acc_enmo_mg < 10);
    assert(p_sleep > 180);

    /* Test Buzzer blanking flag */
    kx_dsp_feed_acc(&dsp, 2.5f, 2.5f, 2.5f, true);
    kx_epoch_record_t buz_rec;
    kx_dsp_finalize_epoch(&dsp, 1795820430UL, true, &buz_rec);
    assert((buz_rec.flags & KX_FLAG_BUZZER_ACTIVE) != 0);
    assert(buz_rec.acc_enmo_mg == 0); /* Contaminated sample was ignored */

    /* Test Night-level clinical metrics: 2 Wake (1m SOL) + 6 Sleep + 2 Wake (1m WASO) + 4 Sleep = 14 epochs (7.0 min TIB) */
    const uint8_t probs[14] = {20, 20, 230, 230, 230, 230, 230, 230, 10, 10, 230, 230, 230, 230};
    kx_sleep_metrics_t m;
    kx_sleep_algo_compute_metrics(probs, 14, 128, &m);
    assert(fabsf(m.tib_min - 7.0f) < 0.01f);
    assert(fabsf(m.tst_min - 5.0f) < 0.01f);
    assert(fabsf(m.sol_min - 1.0f) < 0.01f);
    assert(fabsf(m.waso_min - 1.0f) < 0.01f);
    assert(m.se_pct > 70.0f && m.se_pct < 72.0f);

    printf("[PASS] test_dsp_and_sleep_algo (HR=%.1f bpm, RMSSD=%.1f ms, SpO2=%.1f%%, Z=%.1f deg, P(Sleep)=%u/255, SE=%.1f%%)\n",
           sleep_rec.hr_mean_x10 / 10.0f,
           (sleep_rec.rmssd_ms_x10 != KX_INVALID_U16) ? (sleep_rec.rmssd_ms_x10 / 10.0f) : -1.0f,
           sleep_rec.spo2_mean_x10 / 10.0f,
           sleep_rec.acc_z_angle_x10 / 10.0f,
           (unsigned)p_sleep, m.se_pct);
}

int main(void) {
    test_protocol_and_crc();
    test_dsp_and_sleep_algo();
    printf("ALL TIER-3 PURE-C HOST TESTS PASSED!\n");
    return 0;
}
