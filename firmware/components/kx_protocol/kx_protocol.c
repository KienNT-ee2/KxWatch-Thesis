#include "kx_protocol.h"

#include <string.h>

uint16_t kx_crc16_ccitt_false(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFU;
    if (data == NULL) {
        return crc;
    }
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

void kx_session_header_init(kx_session_header_t *hdr,
                            uint32_t device_id,
                            uint32_t session_id,
                            uint32_t tib_start_ts,
                            kx_tib_trigger_t start_trigger,
                            uint8_t battery_start_pct,
                            uint8_t header_flags) {
    if (hdr == NULL) return;
    memset(hdr, 0, sizeof(*hdr));
    hdr->magic = KX_MAGIC_SESSION;
    hdr->proto_ver = KX_PROTO_VERSION;
    hdr->msg_type = KX_MSG_SESSION_HEADER;
    hdr->device_id = device_id;
    hdr->session_id = session_id;
    hdr->tib_start_ts = tib_start_ts;
    hdr->tib_end_ts = 0;
    hdr->epoch_count = 0;
    hdr->epoch_sec = KX_EPOCH_DURATION_SEC;
    hdr->start_trigger = (uint8_t)start_trigger;
    hdr->end_trigger = (uint8_t)KX_TRIG_UNKNOWN;
    hdr->battery_start_pct = battery_start_pct;
    hdr->battery_end_pct = 0;
    hdr->fw_ver_major = KX_FW_VER_MAJOR;
    hdr->fw_ver_minor = KX_FW_VER_MINOR;
    hdr->header_flags = header_flags;
    kx_session_header_finalize_crc(hdr);
}

void kx_session_header_finalize_crc(kx_session_header_t *hdr) {
    if (hdr == NULL) return;
    hdr->crc16 = kx_crc16_ccitt_false((const uint8_t *)hdr, sizeof(*hdr) - sizeof(hdr->crc16));
}

bool kx_session_header_verify(const kx_session_header_t *hdr) {
    if (hdr == NULL) return false;
    if (hdr->magic != KX_MAGIC_SESSION || hdr->proto_ver != KX_PROTO_VERSION ||
        hdr->msg_type != KX_MSG_SESSION_HEADER) {
        return false;
    }
    uint16_t expected = kx_crc16_ccitt_false((const uint8_t *)hdr, sizeof(*hdr) - sizeof(hdr->crc16));
    return (expected == hdr->crc16);
}

void kx_epoch_record_finalize_crc(kx_epoch_record_t *rec) {
    if (rec == NULL) return;
    rec->crc16 = kx_crc16_ccitt_false((const uint8_t *)rec, sizeof(*rec) - sizeof(rec->crc16));
}

bool kx_epoch_record_verify(const kx_epoch_record_t *rec) {
    if (rec == NULL) return false;
    uint16_t expected = kx_crc16_ccitt_false((const uint8_t *)rec, sizeof(*rec) - sizeof(rec->crc16));
    return (expected == rec->crc16);
}

void kx_alert_packet_finalize_crc(kx_alert_packet_t *pkt) {
    if (pkt == NULL) return;
    pkt->crc16 = kx_crc16_ccitt_false((const uint8_t *)pkt, sizeof(*pkt) - sizeof(pkt->crc16));
}

bool kx_alert_packet_verify(const kx_alert_packet_t *pkt) {
    if (pkt == NULL) return false;
    if (pkt->magic != KX_MAGIC_SESSION || pkt->proto_ver != KX_PROTO_VERSION ||
        pkt->msg_type != KX_MSG_ALERT) {
        return false;
    }
    uint16_t expected = kx_crc16_ccitt_false((const uint8_t *)pkt, sizeof(*pkt) - sizeof(pkt->crc16));
    return (expected == pkt->crc16);
}
