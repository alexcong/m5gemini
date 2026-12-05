#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_STATE_IDLE = 0,
    WIFI_STATE_CONNECTING,
    WIFI_STATE_CONNECTED,
    WIFI_STATE_ERROR,
} wifi_state_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;
} wifi_scan_entry_t;

typedef void (*wifi_state_cb_t)(wifi_state_t state, const char* info, void* user_data);

esp_err_t wifi_manager_init(wifi_state_cb_t cb, void* user_data);
esp_err_t wifi_manager_connect(const char* ssid, const char* password);
bool wifi_manager_is_connected(void);
wifi_state_t wifi_manager_get_state(void);
int8_t wifi_manager_get_rssi(void);
void wifi_manager_get_ip(char* buf, size_t len);
esp_err_t wifi_manager_scan(wifi_scan_entry_t* out_list, size_t max_entries, size_t* out_count);

#ifdef __cplusplus
}
#endif
