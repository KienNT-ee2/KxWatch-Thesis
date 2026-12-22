#include "kx_net_config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kx_board.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "kx_portal";

#define NVS_NS_NET          "kx_net"
#define PORTAL_TIMEOUT_US   (180LL * 1000000LL) /* 3 minutes auto-shutdown safety */

static portMUX_TYPE s_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
static kx_net_config_t s_cfg;
static bool s_cfg_loaded = false;

static httpd_handle_t s_httpd = NULL;
static esp_timer_handle_t s_timeout_tmr = NULL;
static esp_timer_handle_t s_close_delay_tmr = NULL;
static volatile bool s_portal_active = false;
static kx_portal_finish_cb_t s_finish_cb = NULL;

/* Declared in kx_storage_sync.c (single-owner Wi-Fi stack lifecycle) */
extern void kx_storage_wifi_ensure_inited(void);
extern void kx_storage_wifi_invalidate_cache(void);
extern void kx_storage_request_portal_stop_async(bool saved);

/* ============================================================================
 * NVS Persistent Network Config (SSID, Password, Backend URL, MQTT URI)
 * ============================================================================ */
static void load_defaults(kx_net_config_t *c) {
    memset(c, 0, sizeof(*c));
    strncpy(c->ssid, CONFIG_KX_WIFI_SSID, sizeof(c->ssid) - 1);
    strncpy(c->password, CONFIG_KX_WIFI_PASSWORD, sizeof(c->password) - 1);
    strncpy(c->backend_url, CONFIG_KX_BACKEND_SYNC_URL, sizeof(c->backend_url) - 1);
    strncpy(c->mqtt_uri, CONFIG_KX_MQTT_BROKER_URI, sizeof(c->mqtt_uri) - 1);
}

esp_err_t kx_net_config_init(void) {
    kx_net_config_t tmp;
    load_defaults(&tmp);

    nvs_handle_t h;
    if (nvs_open(NVS_NS_NET, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(tmp.ssid);
        if (nvs_get_str(h, "ssid", tmp.ssid, &len) != ESP_OK || tmp.ssid[0] == '\0') {
            strncpy(tmp.ssid, CONFIG_KX_WIFI_SSID, sizeof(tmp.ssid) - 1);
        }
        len = sizeof(tmp.password);
        if (nvs_get_str(h, "pass", tmp.password, &len) != ESP_OK) {
            strncpy(tmp.password, CONFIG_KX_WIFI_PASSWORD, sizeof(tmp.password) - 1);
        }
        len = sizeof(tmp.backend_url);
        if (nvs_get_str(h, "backend", tmp.backend_url, &len) != ESP_OK || tmp.backend_url[0] == '\0') {
            strncpy(tmp.backend_url, CONFIG_KX_BACKEND_SYNC_URL, sizeof(tmp.backend_url) - 1);
        }
        len = sizeof(tmp.mqtt_uri);
        if (nvs_get_str(h, "mqtt", tmp.mqtt_uri, &len) != ESP_OK || tmp.mqtt_uri[0] == '\0') {
            strncpy(tmp.mqtt_uri, CONFIG_KX_MQTT_BROKER_URI, sizeof(tmp.mqtt_uri) - 1);
        }
        nvs_close(h);
    }

    portENTER_CRITICAL(&s_cfg_mux);
    s_cfg = tmp;
    s_cfg_loaded = true;
    portEXIT_CRITICAL(&s_cfg_mux);

    ESP_LOGI(TAG, "Net config ready | SSID='%s' | Backend='%s' | MQTT='%s'",
             tmp.ssid, tmp.backend_url, tmp.mqtt_uri);
    return ESP_OK;
}

void kx_net_config_get(kx_net_config_t *out) {
    if (out == NULL) return;
    if (!s_cfg_loaded) {
        load_defaults(out);
        return;
    }
    portENTER_CRITICAL(&s_cfg_mux);
    *out = s_cfg;
    portEXIT_CRITICAL(&s_cfg_mux);
}

esp_err_t kx_net_config_save(const kx_net_config_t *in) {
    if (in == NULL || in->ssid[0] == '\0') return ESP_ERR_INVALID_ARG;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS_NET, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_str(h, "ssid", in->ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "pass", in->password);
    if (err == ESP_OK && in->backend_url[0] != '\0') err = nvs_set_str(h, "backend", in->backend_url);
    if (err == ESP_OK && in->mqtt_uri[0] != '\0')    err = nvs_set_str(h, "mqtt", in->mqtt_uri);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);

    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_cfg_mux);
        s_cfg = *in;
        s_cfg_loaded = true;
        portEXIT_CRITICAL(&s_cfg_mux);
        kx_storage_wifi_invalidate_cache();
        ESP_LOGI(TAG, "Saved NVS net config | SSID='%s' | Backend='%s' | MQTT='%s'",
                 in->ssid, in->backend_url, in->mqtt_uri);
    }
    return err;
}

/* ============================================================================
 * Embedded Responsive Mobile Setup Page (http://192.168.4.1)
 * ============================================================================ */
static const char k_portal_html[] =
    "<!DOCTYPE html><html lang='vi'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>KxWatch Wi-Fi Setup</title><style>"
    "*{box-sizing:border-box;font-family:-apple-system,Segoe UI,Roboto,sans-serif}"
    "body{margin:0;background:#090d16;color:#f4f7ff;padding:18px;display:flex;justify-content:center}"
    ".box{width:100%;max-width:420px;background:#131c30;border:1px solid #253556;border-radius:16px;padding:20px}"
    "h1{margin:0 0 4px;font-size:21px;color:#38d6ff}p.sub{margin:0 0 16px;font-size:13px;color:#8a9ec2}"
    "label{display:block;font-size:12px;color:#8a9ec2;margin:12px 0 4px}"
    "input{width:100%;padding:11px 12px;border-radius:10px;border:1px solid #2c4169;background:#0b1120;color:#fff;font-size:15px}"
    "button{width:100%;padding:12px;border:none;border-radius:10px;font-size:15px;font-weight:600;cursor:pointer;margin-top:12px}"
    ".scan{background:#1b2c4d;color:#38d6ff;border:1px solid #38d6ff}.save{background:#2ed573;color:#090d16}"
    ".list{margin-top:10px;display:flex;flex-direction:column;gap:6px;max-height:180px;overflow:auto}"
    ".ap{display:flex;justify-content:space-between;padding:9px 12px;background:#0d1528;border:1px solid #223254;border-radius:9px;cursor:pointer;font-size:14px}"
    ".ap:hover{border-color:#38d6ff}.msg{margin-top:12px;font-size:13px;text-align:center;min-height:18px;color:#ffb838}"
    "</style></head><body><div class='box'>"
    "<h1>KxWatch Setup</h1><p class='sub' id='dev'>Loading device info...</p>"
    "<button class='scan' id='scanBtn' onclick='scanWifi()'>Quet mang Wi-Fi 2.4GHz</button>"
    "<div class='list' id='apList'></div>"
    "<label>Wi-Fi SSID</label><input id='ssid' placeholder='Ten mang Wi-Fi'>"
    "<label>Wi-Fi Password</label><input id='pass' type='password' placeholder='De trong de giu mat khau cu'>"
    "<label>Backend Sync URL</label><input id='backend' placeholder='http://192.168.1.100:8000/api/v1/sessions/binary'>"
    "<label>MQTT Broker URI</label><input id='mqtt' placeholder='mqtt://192.168.1.100:1883'>"
    "<button class='save' onclick='saveCfg()'>Luu cau hinh vao KxWatch</button>"
    "<div class='msg' id='msg'></div></div><script>"
    "async function loadCfg(){try{let r=await fetch('/api/config');let d=await r.json();"
    "document.getElementById('dev').innerText='Device ID: '+d.device_id+' • Luu vao NVS Flash';"
    "document.getElementById('ssid').value=d.ssid||'';"
    "document.getElementById('backend').value=d.backend_url||'';"
    "document.getElementById('mqtt').value=d.mqtt_uri||'';}catch(e){}}"
    "async function scanWifi(){let b=document.getElementById('scanBtn'),l=document.getElementById('apList');"
    "b.innerText='Dang quet Wi-Fi...';l.innerHTML='';try{let r=await fetch('/api/scan');let a=await r.json();"
    "if(!a.length){l.innerHTML='<div class=ap>Khong tim thay mang 2.4GHz</div>';}"
    "a.forEach(x=>{let d=document.createElement('div');d.className='ap';"
    "d.innerHTML='<span>'+x.ssid+'</span><span>'+x.rssi+' dBm</span>';"
    "d.onclick=()=>{document.getElementById('ssid').value=x.ssid;document.getElementById('pass').focus();};l.appendChild(d);});"
    "}catch(e){l.innerHTML='<div class=ap>Loi quet mang</div>';}b.innerText='Quet lai Wi-Fi 2.4GHz';}"
    "async function saveCfg(){let m=document.getElementById('msg');let ssid=document.getElementById('ssid').value.trim();"
    "if(!ssid){m.innerText='Vui long nhap ten Wi-Fi (SSID)!';return;}"
    "m.innerText='Dang luu vao KxWatch...';try{let r=await fetch('/api/save',{method:'POST',"
    "headers:{'Content-Type':'application/json'},body:JSON.stringify({ssid:ssid,"
    "password:document.getElementById('pass').value,keep_pass:document.getElementById('pass').value.length===0,"
    "backend_url:document.getElementById('backend').value.trim(),mqtt_uri:document.getElementById('mqtt').value.trim()})});"
    "let j=await r.json();if(j.ok){m.style.color='#2ed573';m.innerText='Da luu thanh cong! Dong ho dang tat che do Setup...';}"
    "else{m.style.color='#ff4d6d';m.innerText='Loi: '+(j.error||'Khong luu duoc');}}catch(e){m.innerText='Mat ket noi';}}"
    "loadCfg();</script></body></html>";

static esp_err_t http_get_root_cb(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, k_portal_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t http_get_captive_redirect_cb(httpd_req_t *req) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" KX_PORTAL_AP_IP "/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t http_get_config_cb(httpd_req_t *req) {
    kx_net_config_t cur;
    kx_net_config_get(&cur);

    char dev_str[16];
    snprintf(dev_str, sizeof(dev_str), "%08" PRIX32, kx_board_get_device_id());

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "device_id", dev_str);
    cJSON_AddStringToObject(root, "ssid", cur.ssid);
    cJSON_AddStringToObject(root, "backend_url", cur.backend_url);
    cJSON_AddStringToObject(root, "mqtt_uri", cur.mqtt_uri);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return err;
}

static esp_err_t http_get_scan_cb(httpd_req_t *req) {
    wifi_scan_config_t scfg = {0};
    scfg.show_hidden = false;
    esp_err_t err = esp_wifi_scan_start(&scfg, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "[]", 2);
    }

    uint16_t ap_num = 16;
    wifi_ap_record_t *aps = (wifi_ap_record_t *)calloc(ap_num, sizeof(wifi_ap_record_t));
    if (aps == NULL) {
        return httpd_resp_send_500(req);
    }
    esp_wifi_scan_get_ap_records(&ap_num, aps);

    cJSON *arr = cJSON_CreateArray();
    for (uint16_t i = 0; i < ap_num; i++) {
        const char *ssid = (const char *)aps[i].ssid;
        if (ssid[0] == '\0' || strcmp(ssid, KX_PORTAL_AP_SSID) == 0) continue;

        /* Deduplicate identical SSIDs (keep strongest RSSI first) */
        bool dup = false;
        for (uint16_t j = 0; j < i; j++) {
            if (strcmp((const char *)aps[j].ssid, ssid) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        cJSON *obj = cJSON_CreateObject();
        cJSON_AddStringToObject(obj, "ssid", ssid);
        cJSON_AddNumberToObject(obj, "rssi", aps[i].rssi);
        cJSON_AddItemToArray(arr, obj);
    }
    free(aps);

    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (json == NULL) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    esp_err_t send_err = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return send_err;
}

static void close_delay_tmr_cb(void *arg) {
    (void)arg;
    /* Defer httpd_stop + esp_wifi_stop to storage_sync_task (8 KB stack, single-owner Wi-Fi) */
    kx_storage_request_portal_stop_async(true);
}

static void timeout_tmr_cb(void *arg) {
    (void)arg;
    ESP_LOGW(TAG, "Wi-Fi Setup Portal timed out (3 min) -> scheduling SoftAP stop");
    kx_storage_request_portal_stop_async(false);
}

static esp_err_t http_post_save_cb(httpd_req_t *req) {
    if (req->content_len <= 0 || req->content_len > 512) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "{\"ok\":false,\"error\":\"invalid length\"}", HTTPD_RESP_USE_STRLEN);
    }

    char body[520];
    int received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, body + received, req->content_len - received);
        if (r <= 0) {
            return httpd_resp_send_500(req);
        }
        received += r;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "{\"ok\":false,\"error\":\"bad json\"}", HTTPD_RESP_USE_STRLEN);
    }

    kx_net_config_t updated;
    kx_net_config_get(&updated);

    cJSON *j_ssid = cJSON_GetObjectItem(root, "ssid");
    cJSON *j_pass = cJSON_GetObjectItem(root, "password");
    cJSON *j_keep = cJSON_GetObjectItem(root, "keep_pass");
    cJSON *j_back = cJSON_GetObjectItem(root, "backend_url");
    cJSON *j_mqtt = cJSON_GetObjectItem(root, "mqtt_uri");

    if (!cJSON_IsString(j_ssid) || j_ssid->valuestring[0] == '\0') {
        cJSON_Delete(root);
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "{\"ok\":false,\"error\":\"empty ssid\"}", HTTPD_RESP_USE_STRLEN);
    }

    bool ssid_changed = (strcmp(updated.ssid, j_ssid->valuestring) != 0);
    strncpy(updated.ssid, j_ssid->valuestring, sizeof(updated.ssid) - 1);
    updated.ssid[sizeof(updated.ssid) - 1] = '\0';

    bool keep_old_pass = (cJSON_IsBool(j_keep) && cJSON_IsTrue(j_keep) && !ssid_changed);
    if (!keep_old_pass && cJSON_IsString(j_pass)) {
        strncpy(updated.password, j_pass->valuestring, sizeof(updated.password) - 1);
        updated.password[sizeof(updated.password) - 1] = '\0';
    }
    if (cJSON_IsString(j_back) && j_back->valuestring[0] != '\0') {
        strncpy(updated.backend_url, j_back->valuestring, sizeof(updated.backend_url) - 1);
        updated.backend_url[sizeof(updated.backend_url) - 1] = '\0';
    }
    if (cJSON_IsString(j_mqtt) && j_mqtt->valuestring[0] != '\0') {
        strncpy(updated.mqtt_uri, j_mqtt->valuestring, sizeof(updated.mqtt_uri) - 1);
        updated.mqtt_uri[sizeof(updated.mqtt_uri) - 1] = '\0';
    }
    cJSON_Delete(root);

    esp_err_t err = kx_net_config_save(&updated);
    httpd_resp_set_type(req, "application/json");
    if (err != ESP_OK) {
        return httpd_resp_send(req, "{\"ok\":false,\"error\":\"nvs write failed\"}", HTTPD_RESP_USE_STRLEN);
    }

    esp_err_t send_err = httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);

    /* Close SoftAP 1.2s later so phone browser cleanly receives the JSON response */
    if (s_close_delay_tmr != NULL) {
        esp_timer_stop(s_close_delay_tmr);
        esp_timer_start_once(s_close_delay_tmr, 1200000LL);
    }
    return send_err;
}

esp_err_t kx_net_portal_start(kx_portal_finish_cb_t on_finish) {
    if (s_portal_active) {
        ESP_LOGW(TAG, "Wi-Fi Setup Portal already active");
        return ESP_OK;
    }

    s_finish_cb = on_finish;
    s_portal_active = true;

    kx_storage_wifi_ensure_inited();

    wifi_config_t ap_cfg = {0};
    strncpy((char *)ap_cfg.ap.ssid, KX_PORTAL_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);
    ap_cfg.ap.ssid_len = (uint8_t)strlen(KX_PORTAL_AP_SSID);
    strncpy((char *)ap_cfg.ap.password, KX_PORTAL_AP_PASS, sizeof(ap_cfg.ap.password) - 1);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 2;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

    /* APSTA allows phone to connect to AP while /api/scan scans nearby 2.4 GHz networks */
    esp_wifi_stop();
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start SoftAP: %s", esp_err_to_name(err));
        s_portal_active = false;
        return err;
    }

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    hcfg.max_uri_handlers = 8;
    hcfg.stack_size = 6144;
    hcfg.lru_purge_enable = true;

    err = httpd_start(&s_httpd, &hcfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        esp_wifi_stop();
        s_portal_active = false;
        return err;
    }

    static const httpd_uri_t uri_root = {.uri = "/", .method = HTTP_GET, .handler = http_get_root_cb};
    static const httpd_uri_t uri_cfg  = {.uri = "/api/config", .method = HTTP_GET, .handler = http_get_config_cb};
    static const httpd_uri_t uri_scan = {.uri = "/api/scan", .method = HTTP_GET, .handler = http_get_scan_cb};
    static const httpd_uri_t uri_save = {.uri = "/api/save", .method = HTTP_POST, .handler = http_post_save_cb};
    static const httpd_uri_t uri_204  = {.uri = "/generate_204", .method = HTTP_GET, .handler = http_get_captive_redirect_cb};
    static const httpd_uri_t uri_ios  = {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = http_get_captive_redirect_cb};

    httpd_register_uri_handler(s_httpd, &uri_root);
    httpd_register_uri_handler(s_httpd, &uri_cfg);
    httpd_register_uri_handler(s_httpd, &uri_scan);
    httpd_register_uri_handler(s_httpd, &uri_save);
    httpd_register_uri_handler(s_httpd, &uri_204);
    httpd_register_uri_handler(s_httpd, &uri_ios);

    if (s_timeout_tmr == NULL) {
        esp_timer_create_args_t ta = {.callback = timeout_tmr_cb, .name = "kx_portal_to"};
        esp_timer_create(&ta, &s_timeout_tmr);
    }
    if (s_close_delay_tmr == NULL) {
        esp_timer_create_args_t ca = {.callback = close_delay_tmr_cb, .name = "kx_portal_cls"};
        esp_timer_create(&ca, &s_close_delay_tmr);
    }
    esp_timer_stop(s_timeout_tmr);
    esp_timer_start_once(s_timeout_tmr, PORTAL_TIMEOUT_US);

    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, " Wi-Fi Setup Portal ACTIVE!");
    ESP_LOGI(TAG, "  1. Join Wi-Fi : %s (Pass: %s)", KX_PORTAL_AP_SSID, KX_PORTAL_AP_PASS);
    ESP_LOGI(TAG, "  2. Open URL   : http://%s", KX_PORTAL_AP_IP);
    ESP_LOGI(TAG, "============================================================");
    return ESP_OK;
}

void kx_net_portal_stop(bool notify_cb, bool saved) {
    if (!s_portal_active) return;
    s_portal_active = false;

    if (s_timeout_tmr != NULL) esp_timer_stop(s_timeout_tmr);
    if (s_close_delay_tmr != NULL) esp_timer_stop(s_close_delay_tmr);

    if (s_httpd != NULL) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }

    esp_wifi_stop();
    ESP_LOGI(TAG, "Wi-Fi Setup Portal stopped (saved=%d)", saved ? 1 : 0);

    if (notify_cb && s_finish_cb != NULL) {
        kx_net_config_t cur;
        kx_net_config_get(&cur);
        kx_portal_finish_cb_t cb = s_finish_cb;
        s_finish_cb = NULL;
        cb(saved, cur.ssid);
    }
}

bool kx_net_portal_is_active(void) {
    return s_portal_active;
}
