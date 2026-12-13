#pragma once

/**
 * @file kx_protocol.h
 * @brief Pure C binary protocol definitions matching docs/02_binary_protocol.md (v0x01)
 *        ZERO ESP-IDF dependencies — compiles cleanly on host PC (gcc) & ESP32-S3.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KX_MAGIC_SESSION        0x4B58U /* "KX" */
#define KX_PROTO_VERSION        0x01U

#define KX_MSG_SESSION_HEADER   0x01U
#define KX_MSG_EPOCH_RECORD     0x02U
#define KX_MSG_ALERT            0x03U
#define KX_MSG_RAW_CALIB        0x04U

#define KX_FW_VER_MAJOR         1U
#define KX_FW_VER_MINOR         0U
#define KX_EPOCH_DURATION_SEC   30U

/* Sentinel values for missing/invalid fields (Backend converts to NaN) */
#define KX_INVALID_U16          0xFFFFU
#define KX_INVALID_I16          0x7FFF

/* Bitmask for kx_session_header_t.header_flags (byte [29]) */
#define KX_HDR_FLAG_TIME_UNSYNCED  (1U << 0) /* Session started before UTC time sync */
#define KX_HDR_FLAG_CRASH_RECOVER  (1U << 1) /* Header recovered after unexpected reset */

/* Bitmask for kx_epoch_record_t.flags (byte [25]) */
#define KX_FLAG_WEARING            (1U << 0) /* Wrist wearing detected via IR proximity */
#define KX_FLAG_BUZZER_ACTIVE      (1U << 1) /* Buzzer active during epoch (artifact) */
#define KX_FLAG_MOTION_ARTIFACT    (1U << 2) /* Heavy motion reduced PPG reliability */
#define KX_FLAG_SLEEP_MODE         (1U << 3) /* Inside SLEEP_MONITORING session */
#define KX_FLAG_HR_VALID           (1U << 4) /* HR/RMSSD valid (ppg_sqi >= threshold) */
#define KX_FLAG_SPO2_VALID         (1U << 5) /* SpO2 valid */
#define KX_FLAG_TEMP_VALID         (1U << 6) /* TMP117 read succeeded */
#define KX_FLAG_EDGE_PRED_VALID    (1U << 7) /* edge_sleep_prob populated (Phase 2 A3) */

typedef enum {
    KX_TRIG_UNKNOWN     = 0,
    KX_TRIG_HOTKEY      = 1, /* Physical hotkey 2s hold */
    KX_TRIG_TOUCHSCREEN = 2, /* ST7789 Sleep/Wake button */
    KX_TRIG_APP_REMOTE  = 3, /* Flutter App command */
    KX_TRIG_AUTO_DETECT = 4  /* Automatic fallback */
} kx_tib_trigger_t;

typedef enum {
    KX_ALERT_SOS_BUTTON = 1,
    KX_ALERT_HR_HIGH    = 2,
    KX_ALERT_HR_LOW     = 3,
    KX_ALERT_SPO2_LOW   = 4,
    KX_ALERT_TEMP_HIGH  = 5,
    KX_ALERT_LOW_BAT    = 6
} kx_alert_type_t;

/* 2.1. Session Header (32 bytes, Python struct: <HBBIIIIHBBBBBBBBH) */
typedef struct __attribute__((packed)) {
    uint16_t magic;             /* [0..1]   0x4B58 ("KX") */
    uint8_t  proto_ver;         /* [2]      0x01 */
    uint8_t  msg_type;          /* [3]      0x01 (SESSION_HEADER) */
    uint32_t device_id;         /* [4..7]   Last 4 bytes of ESP32-S3 MAC */
    uint32_t session_id;        /* [8..11]  Unix timestamp at session creation */
    uint32_t tib_start_ts;      /* [12..15] Time in Bed start (Unix UTC, sec) */
    uint32_t tib_end_ts;        /* [16..19] Time in Bed end (0 while open) */
    uint16_t epoch_count;       /* [20..21] Number of kx_epoch_record_t records */
    uint8_t  epoch_sec;         /* [22]     30 seconds */
    uint8_t  start_trigger;     /* [23]     kx_tib_trigger_t */
    uint8_t  end_trigger;       /* [24]     kx_tib_trigger_t */
    uint8_t  battery_start_pct; /* [25]     0..100% */
    uint8_t  battery_end_pct;   /* [26]     0..100% */
    uint8_t  fw_ver_major;      /* [27]     Firmware major */
    uint8_t  fw_ver_minor;      /* [28]     Firmware minor */
    uint8_t  header_flags;      /* [29]     Bitmask KX_HDR_FLAG_* */
    uint16_t crc16;             /* [30..31] CRC-16/CCITT-FALSE over [0..29] */
} kx_session_header_t;

/* 2.2. 30-second Epoch Feature Record (32 bytes, Python struct: <IHHHHhHHHhHBBBBHH) */
typedef struct __attribute__((packed)) {
    uint32_t epoch_ts;          /* [0..3]   Unix UTC timestamp of epoch start */
    uint16_t hr_mean_x10;       /* [4..5]   Mean HR * 10 (bpm; 0xFFFF = invalid) */
    uint16_t hr_std_x10;        /* [6..7]   Std HR * 10 (0xFFFF = invalid) */
    uint16_t rmssd_ms_x10;      /* [8..9]   RMSSD * 10 (ms; 0xFFFF = invalid) */
    uint16_t spo2_mean_x10;     /* [10..11] Mean SpO2 * 10 (%; 0xFFFF = invalid) */
    int16_t  temp_c_x100;       /* [12..13] Skin Temp * 100 (degC; 0x7FFF = invalid) */
    uint16_t acc_enmo_mg;       /* [14..15] Mean ENMO (mg) */
    uint16_t acc_mad_mg;        /* [16..17] Mean Amplitude Deviation (mg) */
    uint16_t acc_activity_cnt;  /* [18..19] Actigraphy activity count */
    int16_t  acc_z_angle_x10;   /* [20..21] Mean Z-angle * 10 (-900..+900 deg*10) */
    uint16_t acc_angle_chg_x10; /* [22..23] Sum |delta Z-angle| * 10 */
    uint8_t  ppg_sqi;           /* [24]     Signal Quality Index (0..100) */
    uint8_t  flags;             /* [25]     Bitmask KX_FLAG_* */
    uint8_t  edge_sleep_prob;   /* [26]     Phase 2 A3 sleep probability (0..255) */
    uint8_t  acc_max_g_x100;    /* [27]     Peak dynamic accel * 100 (g*100) */
    uint16_t ibi_count;         /* [28..29] Valid IBI count in 30s */
    uint16_t crc16;             /* [30..31] CRC-16/CCITT-FALSE over [0..29] */
} kx_epoch_record_t;

/* 2.3. Realtime Alert Packet (24 bytes, Python struct: <HBBIIBBHHhBBH) */
typedef struct __attribute__((packed)) {
    uint16_t magic;             /* [0..1]   0x4B58 */
    uint8_t  proto_ver;         /* [2]      0x01 */
    uint8_t  msg_type;          /* [3]      0x03 (ALERT) */
    uint32_t device_id;         /* [4..7]   */
    uint32_t alert_ts;          /* [8..11]  Unix UTC timestamp */
    uint8_t  alert_type;        /* [12]     kx_alert_type_t */
    uint8_t  severity;          /* [13]     1=Warning, 2=Critical */
    uint16_t hr_x10;            /* [14..15] */
    uint16_t spo2_x10;          /* [16..17] */
    int16_t  temp_c_x100;       /* [18..19] */
    uint8_t  battery_pct;       /* [20]     */
    uint8_t  reserved;          /* [21]     */
    uint16_t crc16;             /* [22..23] CRC-16/CCITT-FALSE over [0..21] */
} kx_alert_packet_t;

/* 2.4. Raw Calibration Frame (20 bytes, Debug/Lab only) */
typedef struct __attribute__((packed)) {
    uint32_t ts_ms;             /* [0..3]   Monotonic ms */
    int16_t  ax_mg;             /* [4..5]   */
    int16_t  ay_mg;             /* [6..7]   */
    int16_t  az_mg;             /* [8..9]   */
    uint32_t ppg_red;           /* [10..13] */
    uint32_t ppg_ir;            /* [14..17] */
    uint16_t crc16;             /* [18..19] CRC-16/CCITT-FALSE over [0..17] */
} kx_raw_calib_frame_t;

_Static_assert(sizeof(kx_session_header_t) == 32, "kx_session_header_t MUST be 32 bytes");
_Static_assert(sizeof(kx_epoch_record_t) == 32,   "kx_epoch_record_t MUST be 32 bytes");
_Static_assert(sizeof(kx_alert_packet_t) == 24,   "kx_alert_packet_t MUST be 24 bytes");
_Static_assert(sizeof(kx_raw_calib_frame_t) == 20,"kx_raw_calib_frame_t MUST be 20 bytes");

/** CRC-16/CCITT-FALSE (poly=0x1021, init=0xFFFF, xorout=0x0000) */
uint16_t kx_crc16_ccitt_false(const uint8_t *data, size_t len);

void kx_session_header_init(kx_session_header_t *hdr,
                            uint32_t device_id,
                            uint32_t session_id,
                            uint32_t tib_start_ts,
                            kx_tib_trigger_t start_trigger,
                            uint8_t battery_start_pct,
                            uint8_t header_flags);
void kx_session_header_finalize_crc(kx_session_header_t *hdr);
bool kx_session_header_verify(const kx_session_header_t *hdr);

void kx_epoch_record_finalize_crc(kx_epoch_record_t *rec);
bool kx_epoch_record_verify(const kx_epoch_record_t *rec);

void kx_alert_packet_finalize_crc(kx_alert_packet_t *pkt);
bool kx_alert_packet_verify(const kx_alert_packet_t *pkt);

#ifdef __cplusplus
}
#endif
