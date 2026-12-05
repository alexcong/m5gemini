#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GEMINI_TEXT_EVT_THINKING = 0,
    GEMINI_TEXT_EVT_DELTA,
    GEMINI_TEXT_EVT_DONE,
    GEMINI_TEXT_EVT_ERROR,
} gemini_text_evt_type_t;

typedef struct {
    const char* model_id;
    const char* thinking_level;
    const char* api_key;
    const char* system_instruction;  // Optional; nullptr or "" omits systemInstruction
    bool enable_google_search;
    bool enable_url_context;
    bool enable_code_execution;
} gemini_text_opts_t;

typedef void (*gemini_text_cb_t)(uint32_t req_id, gemini_text_evt_type_t evt, const char* text, void* user_data);

esp_err_t gemini_text_init(gemini_text_cb_t cb, void* user_data);

// Starts an asynchronous streaming request using "gemini-4-hydrogen" or "gemini-4-neon".
// If out_req_id is non-null, receives the unique non-zero ID for this request.
esp_err_t gemini_text_send(const gemini_text_opts_t* opts, const char* user_prompt, uint32_t* out_req_id);

void gemini_text_cancel(void);
bool gemini_text_is_busy(void);
void gemini_text_clear_history(void);

#ifdef __cplusplus
}
#endif
