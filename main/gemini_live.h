#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GEMINI_LIVE_STATE_IDLE = 0,
    GEMINI_LIVE_STATE_CONNECTING,
    GEMINI_LIVE_STATE_LISTENING,
    GEMINI_LIVE_STATE_SPEAKING,
    GEMINI_LIVE_STATE_ERROR,
} gemini_live_state_t;

typedef enum {
    GEMINI_LIVE_EVT_STATE = 0,
    GEMINI_LIVE_EVT_USER_TRANSCRIPT,
    GEMINI_LIVE_EVT_MODEL_TRANSCRIPT,
    GEMINI_LIVE_EVT_TURN_COMPLETE,
    GEMINI_LIVE_EVT_INTERRUPTED,
    GEMINI_LIVE_EVT_NOTICE,
    GEMINI_LIVE_EVT_ERROR,
} gemini_live_evt_type_t;

typedef void (*gemini_live_cb_t)(gemini_live_evt_type_t evt,
                                 gemini_live_state_t state,
                                 const char* text,
                                 void* user_data);

esp_err_t gemini_live_init(gemini_live_cb_t cb, void* user_data);
esp_err_t gemini_live_start(const char* api_key,
                            const char* voice_name,
                            audio_echo_mode_t echo_mode,
                            bool enable_google_search,
                            const char* system_instruction);
void gemini_live_stop(void);
bool gemini_live_is_running(void);
bool gemini_live_get_active_google_search(void);
gemini_live_state_t gemini_live_get_state(void);

void gemini_live_set_muted(bool muted);
bool gemini_live_is_muted(void);
void gemini_live_set_echo_mode(audio_echo_mode_t mode);
void gemini_live_set_ptt_active(bool active);
bool gemini_live_is_ptt_active(void);

// Barge-in / flush speaker playback immediately
void gemini_live_interrupt(void);

// Send a typed text turn into the active Live session (Gemini will reply with voice!)
esp_err_t gemini_live_send_text(const char* text);

#ifdef __cplusplus
}
#endif
