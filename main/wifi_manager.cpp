#include "wifi_manager.h"

#include <string.h>
#include <stdio.h>
#include <algorithm>
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char* TAG = "wifi_mgr";

static wifi_state_cb_t s_cb = nullptr;
static void* s_cb_arg = nullptr;
static volatile wifi_state_t s_state = WIFI_STATE_IDLE;
static volatile int8_t s_cached_rssi = -127;
static char s_ip_str[32] = "";
static char s_target_ssid[64] = "";
static char s_target_pass[64] = "";
static bool s_wifi_started = false;
static bool s_sntp_started = false;
static volatile bool s_want_connect = false;
static int s_retry_count = 0;
static SemaphoreHandle_t s_wifi_mutex = nullptr;
static esp_timer_handle_t s_retry_timer = nullptr;
static TaskHandle_t s_bg_task = nullptr;

static void notify(wifi_state_t st, const char* msg)
{
    s_state = st;
    if (st != WIFI_STATE_CONNECTED) {
        s_cached_rssi = -127;
    }
    if (s_cb) {
        s_cb(st, msg ? msg : "", s_cb_arg);
    }
}

static void start_sntp_once(void)
{
    if (s_sntp_started) return;
    s_sntp_started = true;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "time.google.com");
    esp_sntp_setservername(1, "pool.ntp.org");
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started");
}

static void cancel_retry_timer(void)
{
    if (s_retry_timer) {
        esp_timer_stop(s_retry_timer);
    }
}

static void wifi_retry_timer_cb(void* arg)
{
    (void)arg;
    // Never call blocking SDIO Wi-Fi RPCs inside esp_timer callback; wake background worker instead
    if (s_bg_task) {
        xTaskNotifyGive(s_bg_task);
    }
}

static void wifi_bg_task(void* arg)
{
    (void)arg;
    while (true) {
        uint32_t notified = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(3000));
        if (notified > 0) {
            if (s_wifi_started && s_want_connect && s_target_ssid[0] != '\0' &&
                s_state != WIFI_STATE_CONNECTED) {
                esp_wifi_connect();
            }
        }
        // Periodically refresh cached RSSI off the LVGL thread
        if (s_wifi_started && s_state == WIFI_STATE_CONNECTED) {
            wifi_ap_record_t ap = {};
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                s_cached_rssi = ap.rssi;
            }
        }
    }
}

static void wifi_event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                ESP_LOGI(TAG, "WIFI_EVENT_STA_START");
                if (s_want_connect && s_target_ssid[0] != '\0') {
                    notify(WIFI_STATE_CONNECTING, "Connecting...");
                    if (s_bg_task) xTaskNotifyGive(s_bg_task);
                }
                break;

            case WIFI_EVENT_STA_DISCONNECTED: {
                auto* disc = static_cast<wifi_event_sta_disconnected_t*>(event_data);
                ESP_LOGW(TAG, "Disconnected (reason=%d)", disc ? disc->reason : -1);
                s_ip_str[0] = '\0';
                cancel_retry_timer();
                if (s_want_connect && s_target_ssid[0] != '\0') {
                    s_retry_count++;
                    char msg[64];
                    snprintf(msg, sizeof(msg), "Reconnecting (%d)...", s_retry_count);
                    notify(WIFI_STATE_CONNECTING, msg);
                    uint64_t delay_us = (s_retry_count < 5) ? 1000000ULL : 3000000ULL;
                    if (s_retry_timer) {
                        esp_timer_start_once(s_retry_timer, delay_us);
                    }
                } else {
                    notify(WIFI_STATE_IDLE, "Disconnected");
                }
                break;
            }

            default:
                break;
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        auto* evt = static_cast<ip_event_got_ip_t*>(event_data);
        cancel_retry_timer();
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&evt->ip_info.ip));
        s_retry_count = 0;
        ESP_LOGI(TAG, "Got IP: %s", s_ip_str);
        start_sntp_once();
        notify(WIFI_STATE_CONNECTED, s_ip_str);
    }
}

esp_err_t wifi_manager_init(wifi_state_cb_t cb, void* user_data)
{
    s_cb = cb;
    s_cb_arg = user_data;
    if (!s_wifi_mutex) {
        s_wifi_mutex = xSemaphoreCreateMutex();
    }
    if (!s_bg_task) {
        if (xTaskCreatePinnedToCore(wifi_bg_task, "wifi_bg", 4096, nullptr, 4, &s_bg_task, 0) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (!s_retry_timer) {
        esp_timer_create_args_t targs = {};
        targs.callback = wifi_retry_timer_cb;
        targs.name     = "wifi_retry";
        esp_err_t terr = esp_timer_create(&targs, &s_retry_timer);
        if (terr != ESP_OK) return terr;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_netif_t* sta_netif = esp_netif_create_default_wifi_sta();
    if (!sta_netif) {
        ESP_LOGE(TAG, "esp_netif_create_default_wifi_sta failed");
        return ESP_FAIL;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        notify(WIFI_STATE_ERROR, "Wi-Fi init failed");
        return err;
    }

    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr);
    if (err != ESP_OK) return err;
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr);
    if (err != ESP_OK) return err;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        notify(WIFI_STATE_ERROR, "Wi-Fi start failed");
        return err;
    }

    esp_wifi_set_ps(WIFI_PS_NONE);

    s_wifi_started = true;
    ESP_LOGI(TAG, "Wi-Fi STA initialized (ESP-Hosted C6)");
    return ESP_OK;
}

esp_err_t wifi_manager_connect(const char* ssid, const char* password)
{
    if (!s_wifi_started) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);

    s_want_connect = false;
    cancel_retry_timer();
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));

    memset(s_target_ssid, 0, sizeof(s_target_ssid));
    memset(s_target_pass, 0, sizeof(s_target_pass));
    if (ssid) snprintf(s_target_ssid, sizeof(s_target_ssid), "%s", ssid);
    if (password) snprintf(s_target_pass, sizeof(s_target_pass), "%s", password);

    if (s_target_ssid[0] == '\0') {
        notify(WIFI_STATE_IDLE, "No Wi-Fi configured");
        xSemaphoreGive(s_wifi_mutex);
        return ESP_OK;
    }

    wifi_config_t wifi_cfg = {};
    size_t ssid_len = std::min<size_t>(strlen(s_target_ssid), sizeof(wifi_cfg.sta.ssid));
    size_t pass_len = std::min<size_t>(strlen(s_target_pass), sizeof(wifi_cfg.sta.password));
    memcpy(wifi_cfg.sta.ssid, s_target_ssid, ssid_len);
    memcpy(wifi_cfg.sta.password, s_target_pass, pass_len);
    wifi_cfg.sta.threshold.authmode = (pass_len == 0) ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_WPA2_PSK;
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_wifi_mutex);
        return err;
    }

    s_retry_count = 0;
    s_want_connect = true;
    notify(WIFI_STATE_CONNECTING, "Connecting...");
    err = esp_wifi_connect();
    xSemaphoreGive(s_wifi_mutex);
    return err;
}

bool wifi_manager_is_connected(void)
{
    return s_state == WIFI_STATE_CONNECTED;
}

wifi_state_t wifi_manager_get_state(void)
{
    return s_state;
}

int8_t wifi_manager_get_rssi(void)
{
    return s_cached_rssi;
}

void wifi_manager_get_ip(char* buf, size_t len)
{
    if (!buf || len == 0) return;
    snprintf(buf, len, "%s", s_ip_str);
}

esp_err_t wifi_manager_scan(wifi_scan_entry_t* out_list, size_t max_entries, size_t* out_count)
{
    if (!s_wifi_started || !out_list || !out_count) return ESP_ERR_INVALID_ARG;
    *out_count = 0;

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);

    wifi_scan_config_t scan_cfg = {};
    scan_cfg.show_hidden = false;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;

    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_scan_start failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_wifi_mutex);
        return err;
    }

    uint16_t ap_num = 0;
    esp_wifi_scan_get_ap_num(&ap_num);
    if (ap_num == 0) {
        xSemaphoreGive(s_wifi_mutex);
        return ESP_OK;
    }

    uint16_t fetch = ap_num > 24 ? 24 : ap_num;
    auto* records = static_cast<wifi_ap_record_t*>(calloc(fetch, sizeof(wifi_ap_record_t)));
    if (!records) {
        xSemaphoreGive(s_wifi_mutex);
        return ESP_ERR_NO_MEM;
    }

    err = esp_wifi_scan_get_ap_records(&fetch, records);
    if (err == ESP_OK) {
        size_t count = 0;
        for (uint16_t i = 0; i < fetch && count < max_entries; ++i) {
            const char* ssid = reinterpret_cast<const char*>(records[i].ssid);
            if (!ssid[0]) continue;
            bool dup = false;
            for (size_t j = 0; j < count; ++j) {
                if (strcmp(out_list[j].ssid, ssid) == 0) {
                    if (records[i].rssi > out_list[j].rssi) {
                        out_list[j].rssi = records[i].rssi;
                    }
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                snprintf(out_list[count].ssid, sizeof(out_list[count].ssid), "%s", ssid);
                out_list[count].rssi = records[i].rssi;
                out_list[count].open = (records[i].authmode == WIFI_AUTH_OPEN);
                count++;
            }
        }
        *out_count = count;
    }

    free(records);
    xSemaphoreGive(s_wifi_mutex);
    return err;
}
