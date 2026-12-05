#include "gemini_live.h"
#include "audio_manager.h"

#include <string>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_websocket_client.h"
#include "cJSON.h"
#include "mbedtls/base64.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char* TAG = "gemini_live";

static constexpr size_t WS_RX_BUF_CAP   = 196608;  // 192 KB in PSRAM for fragmented WS JSON frames
static constexpr size_t PCM_DEC_BUF_CAP = 147456;  // 144 KB in PSRAM (covers worst-case base64 in 192 KB)
static constexpr size_t MIC_CHUNK_16K   = 1600;    // 100 ms @ 16 kHz = 3200 bytes

static gemini_live_cb_t s_cb = nullptr;
static void* s_cb_arg = nullptr;

static esp_websocket_client_handle_t s_ws = nullptr;
static SemaphoreHandle_t s_lifecycle_mutex = nullptr;
static SemaphoreHandle_t s_tx_mutex = nullptr;
static SemaphoreHandle_t s_mic_done_sem = nullptr;
static TaskHandle_t s_mic_task = nullptr;

static char* s_rx_buf = nullptr;
static size_t s_rx_len = 0;
static bool s_rx_in_msg = false;
static bool s_rx_overflow = false;
static uint8_t* s_pcm_dec_buf = nullptr;

static std::string s_voice_name = "Puck";
static std::string s_system_instruction;
static std::string s_clean_api_key;
static volatile bool s_enable_google_search = true;
static volatile bool s_include_safety_settings = true;
static volatile bool s_retry_without_safety = false;
static volatile gemini_live_state_t s_state = GEMINI_LIVE_STATE_IDLE;
static volatile bool s_running = false;
static volatile bool s_setup_complete = false;
static volatile bool s_muted = false;
static volatile audio_echo_mode_t s_echo_mode = AUDIO_ECHO_AUTO_GATE;
static volatile bool s_ptt_active = false;
static volatile bool s_ptt_send_tail_silence = false;
static volatile bool s_model_turn_active = false;
static volatile bool s_suppress_turn_audio = false;
static volatile bool s_cleanup_scheduled = false;

static void stop_locked(bool keep_error_state, bool keep_retry_key = false);
static esp_err_t start_ws_locked(void);

static std::string trim_whitespace(const char* s)
{
    if (!s) return "";
    std::string out(s);
    size_t start = out.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = out.find_last_not_of(" \t\r\n");
    return out.substr(start, end - start + 1);
}

static bool mentions_voice(const std::string& text)
{
    if (text.empty()) return false;
    return strcasestr(text.c_str(), "voice") != nullptr ||
           strcasestr(text.c_str(), "speech_config") != nullptr ||
           strcasestr(text.c_str(), "speechConfig") != nullptr;
}

static void notify(gemini_live_evt_type_t evt, gemini_live_state_t st, const char* text)
{
    s_state = st;
    if (s_cb) {
        s_cb(evt, st, text ? text : "", s_cb_arg);
    }
}

static void live_cleanup_worker(void* arg)
{
    (void)arg;
    if (s_lifecycle_mutex) {
        xSemaphoreTake(s_lifecycle_mutex, portMAX_DELAY);
        s_cleanup_scheduled = false;
        if (s_retry_without_safety && !s_running) {
            s_retry_without_safety = false;
            stop_locked(true, true);
            if (!s_clean_api_key.empty()) {
                ESP_LOGW(TAG, "Retrying Gemini 4 Live setup without safetySettings");
                (void)start_ws_locked();
            }
        } else if (!s_running && s_ws != nullptr) {
            // Only tear down if no new session has started in the meantime
            stop_locked(true, false);
        }
        xSemaphoreGive(s_lifecycle_mutex);
    }
    vTaskDelete(nullptr);
}

static void schedule_async_cleanup(void)
{
    if (s_cleanup_scheduled) return;
    s_cleanup_scheduled = true;
    if (xTaskCreatePinnedToCore(live_cleanup_worker, "live_clean", 6144, nullptr, 5, nullptr, 0) != pdPASS) {
        s_cleanup_scheduled = false;
    }
}

static bool ws_send_json(const char* json, size_t len)
{
    if (!s_running || !s_tx_mutex) return false;
    if (xSemaphoreTake(s_tx_mutex, pdMS_TO_TICKS(500)) != pdTRUE) return false;
    int sent = -1;
    if (s_running && s_ws && esp_websocket_client_is_connected(s_ws)) {
        sent = esp_websocket_client_send_text(s_ws, json, static_cast<int>(len), pdMS_TO_TICKS(1500));
    }
    xSemaphoreGive(s_tx_mutex);
    return sent >= 0;
}

static void send_setup_message(void)
{
    cJSON* root = cJSON_CreateObject();
    cJSON* setup = cJSON_AddObjectToObject(root, "setup");
    cJSON_AddStringToObject(setup, "model", "models/gemini-4-live");

    cJSON* gen_cfg = cJSON_AddObjectToObject(setup, "generationConfig");
    cJSON* mods = cJSON_AddArrayToObject(gen_cfg, "responseModalities");
    cJSON_AddItemToArray(mods, cJSON_CreateString("AUDIO"));

    cJSON* speech = cJSON_AddObjectToObject(gen_cfg, "speechConfig");
    cJSON* vcfg = cJSON_AddObjectToObject(speech, "voiceConfig");
    cJSON* prebuilt = cJSON_AddObjectToObject(vcfg, "prebuiltVoiceConfig");
    cJSON_AddStringToObject(prebuilt, "voiceName", s_voice_name.c_str());

    // Optional custom system instruction (trimmed; omitted when blank)
    if (!s_system_instruction.empty()) {
        cJSON* sys = cJSON_AddObjectToObject(setup, "systemInstruction");
        cJSON* sys_parts = cJSON_AddArrayToObject(sys, "parts");
        cJSON* sys_part = cJSON_CreateObject();
        cJSON_AddStringToObject(sys_part, "text", s_system_instruction.c_str());
        cJSON_AddItemToArray(sys_parts, sys_part);
    }

    // Disable configurable safety filters across all active Gemini harm categories
    // (HARM_CATEGORY_CIVIC_INTEGRITY is deprecated and omitted to avoid 400/1007 rejections)
    if (s_include_safety_settings) {
        static const char* kHarmCategories[] = {
            "HARM_CATEGORY_HARASSMENT",
            "HARM_CATEGORY_HATE_SPEECH",
            "HARM_CATEGORY_SEXUALLY_EXPLICIT",
            "HARM_CATEGORY_DANGEROUS_CONTENT",
        };
        cJSON* safety = cJSON_AddArrayToObject(setup, "safetySettings");
        for (const char* cat : kHarmCategories) {
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "category", cat);
            cJSON_AddStringToObject(item, "threshold", "OFF");
            cJSON_AddItemToArray(safety, item);
        }
    }

    // Google Search grounding (supported by gemini-4-live; urlContext/codeExecution are text-only)
    if (s_enable_google_search) {
        cJSON* tools = cJSON_AddArrayToObject(setup, "tools");
        cJSON* t = cJSON_CreateObject();
        cJSON_AddObjectToObject(t, "googleSearch");
        cJSON_AddItemToArray(tools, t);
    }

    cJSON_AddObjectToObject(setup, "inputAudioTranscription");
    cJSON_AddObjectToObject(setup, "outputAudioTranscription");

    char* payload = cJSON_PrintUnformatted(root);
    if (payload) {
        ESP_LOGI(TAG, "Sending Gemini 4 Live setup (voice='%s', search=%d, sys_inst_len=%u, safety=%s)",
                 s_voice_name.c_str(), s_enable_google_search,
                 static_cast<unsigned>(s_system_instruction.size()),
                 s_include_safety_settings ? "OFF" : "default");
        ws_send_json(payload, strlen(payload));
        cJSON_free(payload);
    }
    cJSON_Delete(root);
}

static void live_mic_task(void* arg)
{
    (void)arg;
    auto* pcm_buf = static_cast<int16_t*>(
        heap_caps_malloc(MIC_CHUNK_16K * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    constexpr size_t B64_CAP = ((MIC_CHUNK_16K * sizeof(int16_t) + 2) / 3) * 4 + 8;
    constexpr size_t JSON_CAP = B64_CAP + 128;
    auto* b64_buf  = static_cast<unsigned char*>(heap_caps_malloc(B64_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* json_buf = static_cast<char*>(heap_caps_malloc(JSON_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

    if (pcm_buf && b64_buf && json_buf) {
        ESP_LOGI(TAG, "Live mic streaming task started");
        int silence_tail_chunks = 0;

        while (s_running && s_setup_complete) {
            size_t got = audio_manager_read_pcm16k(pcm_buf, MIC_CHUNK_16K);
            if (!s_running || !s_setup_complete) break;
            if (got == 0) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }

            bool spk_playing = audio_manager_is_playing();
            if (s_running && s_setup_complete) {
                if (spk_playing && s_state == GEMINI_LIVE_STATE_LISTENING) {
                    notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_SPEAKING, "");
                } else if (!spk_playing && s_state == GEMINI_LIVE_STATE_SPEAKING) {
                    notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_LISTENING, "");
                }
            }

            if (s_muted) {
                continue;
            }

            bool should_send = true;
            bool send_zero = false;

            audio_echo_mode_t mode = s_echo_mode;
            if (mode == AUDIO_ECHO_PUSH_TO_TALK) {
                if (s_ptt_active) {
                    silence_tail_chunks = 0;
                    should_send = true;
                } else if (s_ptt_send_tail_silence) {
                    s_ptt_send_tail_silence = false;
                    silence_tail_chunks = 5;
                    should_send = true;
                    send_zero = true;
                } else if (silence_tail_chunks > 0) {
                    silence_tail_chunks--;
                    should_send = true;
                    send_zero = true;
                } else {
                    should_send = false;
                }
            } else if (mode == AUDIO_ECHO_AUTO_GATE) {
                if (spk_playing && !audio_manager_headphones_connected()) {
                    should_send = false;
                }
            }

            if (!should_send) {
                continue;
            }

            if (send_zero) {
                memset(pcm_buf, 0, got * sizeof(int16_t));
            }

            size_t b64_len = 0;
            int rc = mbedtls_base64_encode(b64_buf, B64_CAP, &b64_len,
                                           reinterpret_cast<const unsigned char*>(pcm_buf),
                                           got * sizeof(int16_t));
            if (rc != 0 || b64_len == 0) continue;
            b64_buf[b64_len] = '\0';

            int jlen = snprintf(json_buf, JSON_CAP,
                                "{\"realtimeInput\":{\"audio\":{\"mimeType\":\"audio/pcm;rate=16000\",\"data\":\"%s\"}}}",
                                reinterpret_cast<char*>(b64_buf));
            if (jlen > 0 && static_cast<size_t>(jlen) < JSON_CAP) {
                ws_send_json(json_buf, static_cast<size_t>(jlen));
            }
        }
    } else {
        ESP_LOGE(TAG, "Failed to allocate mic streaming buffers");
    }

    ESP_LOGI(TAG, "Live mic streaming task exiting");
    free(pcm_buf);
    free(b64_buf);
    free(json_buf);
    s_mic_task = nullptr;
    if (s_mic_done_sem) {
        xSemaphoreGive(s_mic_done_sem);
    }
    vTaskDelete(nullptr);
}

static void handle_server_json(const char* json, size_t len)
{
    cJSON* root = cJSON_ParseWithLength(json, len);
    if (!root) {
        ESP_LOGW(TAG, "Failed to parse WS JSON (%u bytes)", static_cast<unsigned>(len));
        return;
    }

    if (cJSON_GetObjectItem(root, "setupComplete") != nullptr) {
        ESP_LOGI(TAG, "Gemini 4 Live setupComplete!");
        s_setup_complete = true;
        s_model_turn_active = false;
        s_suppress_turn_audio = false;
        audio_manager_play_chime(true);
        notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_LISTENING, "Connected");
        if (!s_mic_task) {
            if (s_mic_done_sem) xSemaphoreTake(s_mic_done_sem, 0);
            if (xTaskCreatePinnedToCore(live_mic_task, "live_mic", 6144, nullptr, 6, &s_mic_task, 0) != pdPASS) {
                s_mic_task = nullptr;
                if (s_mic_done_sem) xSemaphoreGive(s_mic_done_sem);
                ESP_LOGE(TAG, "Failed to start live_mic task");
            }
        }
        cJSON_Delete(root);
        return;
    }

    cJSON* sc = cJSON_GetObjectItem(root, "serverContent");
    if (sc) {
        cJSON* interrupted = cJSON_GetObjectItem(sc, "interrupted");
        if (cJSON_IsBool(interrupted) && cJSON_IsTrue(interrupted)) {
            s_model_turn_active = false;
            s_suppress_turn_audio = false;
            audio_manager_clear_playback();
            notify(GEMINI_LIVE_EVT_INTERRUPTED, GEMINI_LIVE_STATE_LISTENING, "");
        }

        cJSON* in_tr = cJSON_GetObjectItem(sc, "inputTranscription");
        if (in_tr) {
            cJSON* txt = cJSON_GetObjectItem(in_tr, "text");
            if (cJSON_IsString(txt) && txt->valuestring && txt->valuestring[0] != '\0') {
                notify(GEMINI_LIVE_EVT_USER_TRANSCRIPT, s_state, txt->valuestring);
            }
        }

        cJSON* out_tr = cJSON_GetObjectItem(sc, "outputTranscription");
        if (out_tr) {
            cJSON* txt = cJSON_GetObjectItem(out_tr, "text");
            if (cJSON_IsString(txt) && txt->valuestring && txt->valuestring[0] != '\0') {
                s_model_turn_active = true;
                if (!s_suppress_turn_audio) {
                    notify(GEMINI_LIVE_EVT_MODEL_TRANSCRIPT, s_state, txt->valuestring);
                }
            }
        }

        cJSON* model_turn = cJSON_GetObjectItem(sc, "modelTurn");
        cJSON* parts = model_turn ? cJSON_GetObjectItem(model_turn, "parts") : nullptr;
        if (cJSON_IsArray(parts)) {
            s_model_turn_active = true;
            if (!s_suppress_turn_audio) {
                int n = cJSON_GetArraySize(parts);
                for (int i = 0; i < n; ++i) {
                    if (s_suppress_turn_audio) break;
                    cJSON* part = cJSON_GetArrayItem(parts, i);
                    if (!part) continue;

                    cJSON* inline_data = cJSON_GetObjectItem(part, "inlineData");
                    if (inline_data) {
                        cJSON* data = cJSON_GetObjectItem(inline_data, "data");
                        if (cJSON_IsString(data) && data->valuestring && s_pcm_dec_buf) {
                            uint32_t flush_gen = audio_manager_get_flush_gen();
                            size_t b64_len = strlen(data->valuestring);
                            size_t out_len = 0;
                            int rc = mbedtls_base64_decode(
                                s_pcm_dec_buf, PCM_DEC_BUF_CAP, &out_len,
                                reinterpret_cast<const unsigned char*>(data->valuestring), b64_len);
                            if (rc == 0 && out_len >= 2 && !s_suppress_turn_audio) {
                                if (s_state != GEMINI_LIVE_STATE_SPEAKING) {
                                    notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_SPEAKING, "");
                                }
                                audio_manager_play_pcm24k_guarded(
                                    reinterpret_cast<const int16_t*>(s_pcm_dec_buf), out_len / 2, flush_gen);
                            } else if (rc != 0) {
                                ESP_LOGW(TAG, "Base64 PCM decode failed (rc=%d, b64_len=%u)", rc,
                                         static_cast<unsigned>(b64_len));
                            }
                        }
                    }
                }
            }
        }

        cJSON* tcr = cJSON_GetObjectItem(sc, "turnCompleteReason");
        if (cJSON_IsString(tcr) && tcr->valuestring && tcr->valuestring[0] &&
            strcmp(tcr->valuestring, "TURN_COMPLETE_REASON_UNSPECIFIED") != 0 &&
            strcmp(tcr->valuestring, "NEED_MORE_INPUT") != 0) {
            const char* r = tcr->valuestring;
            ESP_LOGW(TAG, "Live turnCompleteReason: %s", r);
            std::string note;
            if (strcmp(r, "RESPONSE_REJECTED") == 0) {
                note = "Response blocked by server safety filter (RESPONSE_REJECTED)";
            } else if (strstr(r, "PROHIBITED") != nullptr || strstr(r, "SAFETY") != nullptr ||
                       strcmp(r, "BLOCKLIST") == 0 || strcmp(r, "INPUT_OTHER") == 0) {
                note = std::string("Blocked by server safety filter (") + r + ")";
            } else {
                note = std::string("Server turn reason: ") + r;
            }
            notify(GEMINI_LIVE_EVT_NOTICE, s_state, note.c_str());
        }

        cJSON* turn_complete = cJSON_GetObjectItem(sc, "turnComplete");
        if (cJSON_IsBool(turn_complete) && cJSON_IsTrue(turn_complete)) {
            s_model_turn_active = false;
            s_suppress_turn_audio = false;
            notify(GEMINI_LIVE_EVT_TURN_COMPLETE,
                   audio_manager_is_playing() ? GEMINI_LIVE_STATE_SPEAKING : GEMINI_LIVE_STATE_LISTENING, "");
        }
    }

    // Server-side API error payload
    cJSON* err_obj = cJSON_GetObjectItem(root, "error");
    if (cJSON_IsObject(err_obj)) {
        cJSON* emsg = cJSON_GetObjectItem(err_obj, "message");
        cJSON* ecode = cJSON_GetObjectItem(err_obj, "code");
        std::string raw_msg = (cJSON_IsString(emsg) && emsg->valuestring && emsg->valuestring[0])
                                  ? emsg->valuestring
                                  : "Unknown server error";
        std::string err_text;
        if (!s_setup_complete) {
            if (mentions_voice(raw_msg)) {
                err_text = "Voice '" + s_voice_name + "' unavailable";
            } else {
                err_text = "Live setup error";
            }
            if (cJSON_IsNumber(ecode)) {
                err_text += " (" + std::to_string(ecode->valueint) + ")";
            }
            err_text += ": " + raw_msg;
        } else {
            err_text = "Live API error";
            if (cJSON_IsNumber(ecode)) {
                err_text += " (" + std::to_string(ecode->valueint) + ")";
            }
            err_text += ": " + raw_msg;
        }
        ESP_LOGE(TAG, "%s", err_text.c_str());
        if (s_running) {
            s_running = false;
            s_setup_complete = false;
            s_model_turn_active = false;
            s_suppress_turn_audio = false;
            notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, err_text.c_str());
            schedule_async_cleanup();
        }
        cJSON_Delete(root);
        return;
    }

    // goAway: surface server deadline and allow active turn to finish until server closes the socket
    cJSON* go_away = cJSON_GetObjectItem(root, "goAway");
    if (go_away) {
        cJSON* tl = cJSON_GetObjectItem(go_away, "timeLeft");
        char msg[128];
        if (cJSON_IsString(tl) && tl->valuestring && tl->valuestring[0]) {
            snprintf(msg, sizeof(msg), "Server ending session in %s - reconnect when ready.", tl->valuestring);
        } else {
            snprintf(msg, sizeof(msg), "Server ending session soon - reconnect when ready.");
        }
        ESP_LOGW(TAG, "Received goAway: %s", msg);
        notify(GEMINI_LIVE_EVT_NOTICE, s_state, msg);
    }

    cJSON_Delete(root);
}

static void ws_event_handler(void* arg, esp_event_base_t base, int32_t event_id, void* event_data)
{
    (void)arg;
    (void)base;
    auto* data = static_cast<esp_websocket_event_data_t*>(event_data);

    switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            ESP_LOGI(TAG, "WebSocket connected");
            s_rx_len = 0;
            s_rx_in_msg = false;
            s_rx_overflow = false;
            send_setup_message();
            break;

        case WEBSOCKET_EVENT_DATA: {
            if (!s_running || !data) break;

            bool is_start_frame = (data->op_code == 0x01 || data->op_code == 0x02);
            bool is_cont_frame  = (data->op_code == 0x00);

            if (is_start_frame || is_cont_frame) {
                if (!data->data_ptr || data->data_len <= 0) break;

                // Only reset accumulator at the start of a NEW message (not continuation frames)
                if (is_start_frame && data->payload_offset == 0) {
                    s_rx_len = 0;
                    s_rx_in_msg = true;
                    s_rx_overflow = false;
                }

                if (s_rx_in_msg && !s_rx_overflow) {
                    if (s_rx_buf && (s_rx_len + data->data_len) < WS_RX_BUF_CAP) {
                        memcpy(s_rx_buf + s_rx_len, data->data_ptr, data->data_len);
                        s_rx_len += data->data_len;
                        s_rx_buf[s_rx_len] = '\0';
                    } else {
                        ESP_LOGW(TAG, "WS message exceeded %u-byte buffer; discarding",
                                 static_cast<unsigned>(WS_RX_BUF_CAP));
                        s_rx_overflow = true;
                    }
                }

                bool msg_complete = (data->payload_offset + data->data_len >= data->payload_len) && data->fin;
                if (msg_complete) {
                    if (s_rx_in_msg && !s_rx_overflow && s_rx_len > 0) {
                        handle_server_json(s_rx_buf, s_rx_len);
                    }
                    s_rx_len = 0;
                    s_rx_in_msg = false;
                    s_rx_overflow = false;
                }
            } else if (data->op_code == 0x08) {
                uint16_t code = 0;
                std::string reason;
                if (data->data_ptr && data->data_len >= 2) {
                    code = (static_cast<uint8_t>(data->data_ptr[0]) << 8) | static_cast<uint8_t>(data->data_ptr[1]);
                    if (data->data_len > 2) {
                        reason.assign(data->data_ptr + 2, data->data_len - 2);
                    }
                }
                ESP_LOGW(TAG, "WS Close frame: code=%u setup_done=%d reason='%s'",
                         code, s_setup_complete ? 1 : 0, reason.c_str());
                if (s_running) {
                    bool was_setup_complete = s_setup_complete;
                    s_running = false;
                    s_setup_complete = false;
                    s_model_turn_active = false;
                    s_suppress_turn_audio = false;

                    // If the server explicitly rejects the safetySettings field during setup,
                    // retry once without safetySettings so Live Voice still connects cleanly.
                    if (!was_setup_complete && s_include_safety_settings && code == 1007 &&
                        (reason.find("safetySettings") != std::string::npos ||
                         reason.find("safety_settings") != std::string::npos)) {
                        s_include_safety_settings = false;
                        s_retry_without_safety = true;
                        notify(GEMINI_LIVE_EVT_NOTICE, GEMINI_LIVE_STATE_CONNECTING,
                               "Live API rejected safetySettings; reconnecting with server default safety...");
                        schedule_async_cleanup();
                        break;
                    }

                    if (!was_setup_complete) {
                        std::string msg;
                        if (!reason.empty()) {
                            if (mentions_voice(reason)) {
                                msg = "Voice '" + s_voice_name + "' unavailable (" + std::to_string(code) + "): " + reason;
                            } else {
                                msg = "Live setup error (" + std::to_string(code) + "): " + reason;
                            }
                        } else {
                            msg = "Live setup failed (" + std::to_string(code) + "): connection closed before ready";
                        }
                        notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, msg.c_str());
                    } else if (code == 1000) {
                        notify(GEMINI_LIVE_EVT_NOTICE, GEMINI_LIVE_STATE_IDLE,
                               reason.empty() ? "Live session closed normally." : reason.c_str());
                    } else {
                        std::string msg = "Disconnected (" + std::to_string(code) + "): " +
                                          (reason.empty() ? "Connection closed" : reason);
                        notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, msg.c_str());
                    }
                    schedule_async_cleanup();
                }
            }
            break;
        }

        case WEBSOCKET_EVENT_ERROR:
            ESP_LOGE(TAG, "WebSocket error");
            if (s_running) {
                s_running = false;
                s_setup_complete = false;
                s_model_turn_active = false;
                s_suppress_turn_audio = false;
                notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR,
                       "WebSocket TLS error (check Wi-Fi & API key)");
                schedule_async_cleanup();
            }
            break;

        case WEBSOCKET_EVENT_CLOSED:
        case WEBSOCKET_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "WebSocket %s", event_id == WEBSOCKET_EVENT_CLOSED ? "closed" : "disconnected");
            if (s_running) {
                bool was_setup_complete = s_setup_complete;
                s_running = false;
                s_setup_complete = false;
                s_model_turn_active = false;
                s_suppress_turn_audio = false;
                if (!was_setup_complete) {
                    notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR,
                           "Live connection closed before setup completed");
                } else {
                    audio_manager_play_chime(false);
                    notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_IDLE, "Disconnected");
                }
                schedule_async_cleanup();
            }
            break;

        default:
            break;
    }
}

static void stop_locked(bool keep_error_state, bool keep_retry_key)
{
    bool was_running = s_running;
    s_running = false;
    s_setup_complete = false;
    s_model_turn_active = false;
    s_suppress_turn_audio = false;
    if (!keep_retry_key) {
        s_retry_without_safety = false;
        s_clean_api_key.clear();
    }
    if (!keep_error_state) {
        audio_manager_clear_playback();
    }

    // Wait explicitly for live_mic_task to finish before touching s_ws
    if (s_mic_task != nullptr && s_mic_done_sem != nullptr) {
        xSemaphoreTake(s_mic_done_sem, pdMS_TO_TICKS(5000));
    }

    // Acquire TX mutex so no concurrent send_text is using s_ws
    if (s_tx_mutex) xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    esp_websocket_client_handle_t ws = s_ws;
    s_ws = nullptr;
    if (s_tx_mutex) xSemaphoreGive(s_tx_mutex);

    if (ws) {
        esp_websocket_client_close(ws, pdMS_TO_TICKS(500));
        esp_websocket_client_destroy(ws);
    }

    s_rx_len = 0;
    s_rx_in_msg = false;
    s_rx_overflow = false;

    if (was_running) {
        audio_manager_play_chime(false);
    }
    if (!keep_retry_key && (!keep_error_state || s_state != GEMINI_LIVE_STATE_ERROR)) {
        notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_IDLE, "Ready");
    }
}

static esp_err_t start_ws_locked(void)
{
    s_model_turn_active   = false;
    s_suppress_turn_audio = false;
    s_setup_complete      = false;
    s_running             = true;
    s_rx_len              = 0;
    s_rx_in_msg           = false;
    s_rx_overflow         = false;

    // Pass API key via handshake header rather than query string so URI error logs cannot leak it
    static const char* kLiveUri =
        "wss://generativelanguage.googleapis.com/ws/"
        "google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
    std::string headers = std::string("x-goog-api-key: ") + s_clean_api_key + "\r\n";

    esp_websocket_client_config_t ws_cfg = {};
    ws_cfg.uri                    = kLiveUri;
    ws_cfg.headers                = headers.c_str();
    ws_cfg.crt_bundle_attach      = esp_crt_bundle_attach;
    ws_cfg.buffer_size            = 32768;
    ws_cfg.task_stack             = 16384;
    ws_cfg.task_prio              = 6;
    ws_cfg.network_timeout_ms     = 15000;
    ws_cfg.disable_auto_reconnect = true;

    esp_websocket_client_handle_t ws = esp_websocket_client_init(&ws_cfg);
    if (!ws) {
        s_running = false;
        s_clean_api_key.clear();
        notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, "Failed to init WebSocket");
        return ESP_FAIL;
    }

    xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    s_ws = ws;
    xSemaphoreGive(s_tx_mutex);

    esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, ws_event_handler, nullptr);
    notify(GEMINI_LIVE_EVT_STATE, GEMINI_LIVE_STATE_CONNECTING, "Connecting to Gemini 4 Live...");

    esp_err_t err = esp_websocket_client_start(ws);
    if (err != ESP_OK) {
        stop_locked(false, false);
        notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, "Failed to start WebSocket");
        return err;
    }

    return ESP_OK;
}

esp_err_t gemini_live_init(gemini_live_cb_t cb, void* user_data)
{
    s_cb = cb;
    s_cb_arg = user_data;
    if (!s_lifecycle_mutex) s_lifecycle_mutex = xSemaphoreCreateMutex();
    if (!s_tx_mutex) s_tx_mutex = xSemaphoreCreateMutex();
    if (!s_mic_done_sem) {
        s_mic_done_sem = xSemaphoreCreateBinary();
        if (s_mic_done_sem) xSemaphoreGive(s_mic_done_sem);
    }
    if (!s_rx_buf) {
        s_rx_buf = static_cast<char*>(heap_caps_malloc(WS_RX_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!s_pcm_dec_buf) {
        s_pcm_dec_buf = static_cast<uint8_t*>(heap_caps_malloc(PCM_DEC_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    return (s_lifecycle_mutex && s_tx_mutex && s_mic_done_sem && s_rx_buf && s_pcm_dec_buf) ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t gemini_live_start(const char* api_key,
                            const char* voice_name,
                            audio_echo_mode_t echo_mode,
                            bool enable_google_search,
                            const char* system_instruction)
{
    if (!s_lifecycle_mutex) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lifecycle_mutex, portMAX_DELAY);

    if (s_running || s_retry_without_safety || s_ws != nullptr) {
        stop_locked(false, false);
    }
    if (!api_key || !api_key[0]) {
        notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, "Missing Gemini API key");
        xSemaphoreGive(s_lifecycle_mutex);
        return ESP_ERR_INVALID_ARG;
    }

    std::string trimmed_voice = trim_whitespace(voice_name);
    s_voice_name              = trimmed_voice.empty() ? "Puck" : trimmed_voice;
    s_system_instruction      = trim_whitespace(system_instruction);
    s_enable_google_search    = enable_google_search;
    s_echo_mode               = echo_mode;
    s_include_safety_settings = true;
    s_retry_without_safety    = false;
    s_muted      = false;
    s_ptt_active = false;
    s_ptt_send_tail_silence = false;

    // Strip CR/LF/control characters so API key cannot inject extra HTTP handshake headers
    std::string clean_key;
    for (const char* p = api_key; *p; ++p) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (c >= 0x21 && c <= 0x7E) clean_key.push_back(static_cast<char>(c));
    }
    if (clean_key.empty()) {
        notify(GEMINI_LIVE_EVT_ERROR, GEMINI_LIVE_STATE_ERROR, "Invalid Gemini API key");
        xSemaphoreGive(s_lifecycle_mutex);
        return ESP_ERR_INVALID_ARG;
    }
    s_clean_api_key = std::move(clean_key);

    esp_err_t err = start_ws_locked();
    xSemaphoreGive(s_lifecycle_mutex);
    return err;
}

void gemini_live_stop(void)
{
    if (!s_lifecycle_mutex) return;
    xSemaphoreTake(s_lifecycle_mutex, portMAX_DELAY);
    stop_locked(false);
    xSemaphoreGive(s_lifecycle_mutex);
}

bool gemini_live_is_running(void)
{
    return s_running || s_retry_without_safety;
}

bool gemini_live_get_active_google_search(void)
{
    return s_enable_google_search;
}

gemini_live_state_t gemini_live_get_state(void)
{
    return s_state;
}

void gemini_live_set_muted(bool muted)
{
    s_muted = muted;
}

bool gemini_live_is_muted(void)
{
    return s_muted;
}

void gemini_live_set_echo_mode(audio_echo_mode_t mode)
{
    s_echo_mode = mode;
}

void gemini_live_set_ptt_active(bool active)
{
    if (!active && s_ptt_active) {
        s_ptt_send_tail_silence = true;
    }
    s_ptt_active = active;
}

bool gemini_live_is_ptt_active(void)
{
    return s_ptt_active;
}

void gemini_live_interrupt(void)
{
    if (s_model_turn_active) {
        s_suppress_turn_audio = true;
    }
    audio_manager_clear_playback();
    if (s_running && s_setup_complete) {
        notify(GEMINI_LIVE_EVT_INTERRUPTED, GEMINI_LIVE_STATE_LISTENING, "");
    }
}

esp_err_t gemini_live_send_text(const char* text)
{
    if (!s_running || !s_setup_complete || !text || !text[0]) {
        return ESP_ERR_INVALID_STATE;
    }

    cJSON* root = cJSON_CreateObject();
    cJSON* cc = cJSON_AddObjectToObject(root, "clientContent");
    cJSON* turns = cJSON_AddArrayToObject(cc, "turns");
    cJSON* turn = cJSON_CreateObject();
    cJSON_AddStringToObject(turn, "role", "user");
    cJSON* parts = cJSON_AddArrayToObject(turn, "parts");
    cJSON* part = cJSON_CreateObject();
    cJSON_AddStringToObject(part, "text", text);
    cJSON_AddItemToArray(parts, part);
    cJSON_AddItemToArray(turns, turn);
    cJSON_AddBoolToObject(cc, "turnComplete", true);

    char* payload = cJSON_PrintUnformatted(root);
    bool ok = false;
    if (payload) {
        ok = ws_send_json(payload, strlen(payload));
        cJSON_free(payload);
    }
    cJSON_Delete(root);
    return ok ? ESP_OK : ESP_FAIL;
}
