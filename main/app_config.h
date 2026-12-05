#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_MODE_LIVE = 0,
    APP_MODE_HYDROGEN = 1,
    APP_MODE_NEON = 2,
} app_mode_t;

typedef enum {
    AUDIO_ECHO_AUTO_GATE = 0,
    AUDIO_ECHO_PUSH_TO_TALK = 1,
    AUDIO_ECHO_OPEN_MIC = 2,
} audio_echo_mode_t;

typedef struct {
    char wifi_ssid[64];
    char wifi_pass[64];
    char api_key[128];
    char voice_name[24];
    char thinking_level[16];
    char system_instruction[512];  // Optional; empty = none
    uint8_t volume;                // 0..100
    uint8_t brightness;            // 15..100
    uint8_t echo_mode;             // audio_echo_mode_t
    uint8_t active_mode;           // app_mode_t
    bool tool_google_search;       // Google Search grounding (Text + Live)
    bool tool_url_context;         // URL Context (Text: Hydrogen & Neon)
    bool tool_code_exec;           // Code Execution (Text: Hydrogen & Neon)
} app_config_t;

esp_err_t app_config_init(void);
void app_config_get(app_config_t* out);
esp_err_t app_config_save(const app_config_t* cfg);

#ifdef __cplusplus
}
#endif
