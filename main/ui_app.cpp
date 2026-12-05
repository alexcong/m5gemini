#include "ui_app.h"
#include "app_config.h"
#include "wifi_manager.h"
#include "audio_manager.h"
#include "gemini_text.h"
#include "gemini_live.h"

#include "m5_tab5_component.h"
#include "m5_tab5_keyboard.h"
#include "lvgl_port.h"
#include "lvgl.h"

#include <string>
#include <deque>
#include <vector>
#include <memory>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

LV_FONT_DECLARE(lv_font_montserrat_14);
LV_FONT_DECLARE(lv_font_montserrat_16);
LV_FONT_DECLARE(lv_font_montserrat_18);
LV_FONT_DECLARE(lv_font_montserrat_20);
LV_FONT_DECLARE(lv_font_montserrat_24);
LV_FONT_DECLARE(lv_font_montserrat_28);
LV_FONT_DECLARE(lv_font_montserrat_36);
LV_FONT_DECLARE(lv_font_source_han_sans_sc_16_cjk);

static const char* TAG = "ui_app";

// Composite fonts: crisp Montserrat for Latin/symbols + HarmonyOS Sans SC (TinyTTF in PSRAM) for full CJK
static uint8_t* s_cjk_ttf_buf = nullptr;
static lv_font_t* s_cjk_ttf_20 = nullptr;
static lv_font_t* s_cjk_ttf_16 = nullptr;
static lv_font_t s_chat_font;
static lv_font_t s_notice_font;
static bool s_fonts_ready = false;

static void init_cjk_fonts(void)
{
    if (s_fonts_ready) return;
    s_chat_font   = lv_font_montserrat_20;
    s_notice_font = lv_font_montserrat_16;

    const lv_font_t* fallback_20 = &lv_font_source_han_sans_sc_16_cjk;
    const lv_font_t* fallback_16 = &lv_font_source_han_sans_sc_16_cjk;

#if LV_USE_TINY_TTF
    const esp_partition_t* part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, static_cast<esp_partition_subtype_t>(0x40), "cjk_font");
    if (part && part->size > 16) {
        struct {
            char magic[4];
            uint32_t size;
            uint32_t reserved[2];
        } hdr = {};
        if (esp_partition_read(part, 0, &hdr, sizeof(hdr)) == ESP_OK &&
            memcmp(hdr.magic, "M5FN", 4) == 0 &&
            hdr.size > 1024 && hdr.size <= (part->size - sizeof(hdr))) {
            s_cjk_ttf_buf = static_cast<uint8_t*>(
                heap_caps_malloc(hdr.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (s_cjk_ttf_buf) {
                bool read_ok = true;
                size_t offset = 0;
                while (offset < hdr.size) {
                    size_t chunk = std::min<size_t>(65536, hdr.size - offset);
                    if (esp_partition_read(part, sizeof(hdr) + offset, s_cjk_ttf_buf + offset, chunk) != ESP_OK) {
                        read_ok = false;
                        break;
                    }
                    offset += chunk;
                }
                if (read_ok) {
                    s_cjk_ttf_20 = lv_tiny_ttf_create_data_ex(s_cjk_ttf_buf, hdr.size, 22, LV_FONT_KERNING_NONE, 512);
                    s_cjk_ttf_16 = lv_tiny_ttf_create_data_ex(s_cjk_ttf_buf, hdr.size, 18, LV_FONT_KERNING_NONE, 256);
                    if (s_cjk_ttf_20) fallback_20 = s_cjk_ttf_20;
                    if (s_cjk_ttf_16) fallback_16 = s_cjk_ttf_16;
                    ESP_LOGI(TAG, "Loaded CJK TrueType font from flash (%lu bytes -> PSRAM)",
                             static_cast<unsigned long>(hdr.size));
                } else {
                    free(s_cjk_ttf_buf);
                    s_cjk_ttf_buf = nullptr;
                    ESP_LOGW(TAG, "Failed to read cjk_font partition; using built-in CJK fallback");
                }
            }
        } else {
            ESP_LOGW(TAG, "cjk_font partition has no font image; using built-in CJK fallback");
        }
    }
#endif

    s_chat_font.fallback = fallback_20;
    if (fallback_20) {
        if (fallback_20->line_height > s_chat_font.line_height) s_chat_font.line_height = fallback_20->line_height;
        if (fallback_20->base_line > s_chat_font.base_line) s_chat_font.base_line = fallback_20->base_line;
    }

    s_notice_font.fallback = fallback_16;
    if (fallback_16) {
        if (fallback_16->line_height > s_notice_font.line_height) s_notice_font.line_height = fallback_16->line_height;
        if (fallback_16->base_line > s_notice_font.base_line) s_notice_font.base_line = fallback_16->base_line;
    }
    s_fonts_ready = true;
}

// Theme palette (Gemini Deep Space Dark)
static constexpr uint32_t COL_BG          = 0x0B0F17;
static constexpr uint32_t COL_SURFACE     = 0x131A26;
static constexpr uint32_t COL_SURFACE_ALT = 0x1A2334;
static constexpr uint32_t COL_BORDER      = 0x253247;
static constexpr uint32_t COL_TEXT        = 0xF1F5F9;
static constexpr uint32_t COL_TEXT_DIM    = 0x94A3B8;
static constexpr uint32_t COL_BLUE        = 0x4F8BFF;
static constexpr uint32_t COL_VIOLET      = 0x8B5CF6;
static constexpr uint32_t COL_CYAN        = 0x06B6D4;
static constexpr uint32_t COL_GREEN       = 0x10B981;
static constexpr uint32_t COL_AMBER       = 0xF59E0B;
static constexpr uint32_t COL_RED         = 0xEF4444;
static constexpr uint32_t COL_USER_BUBBLE = 0x1D3557;
static constexpr uint32_t COL_AI_BUBBLE   = 0x161E2E;

static const char* kThinkLevels[] = {"low", "medium", "high"};
static constexpr size_t kThinkCount = sizeof(kThinkLevels) / sizeof(kThinkLevels[0]);

static const char* kEchoLabels[] = {"Auto Gate", "Push-to-Talk", "Open Mic"};

// ── Thread-safe UI event queue ───────────────────────────────────────────────
enum class UiEvtKind {
    WIFI_STATE,
    WIFI_SCAN_DONE,
    TEXT_THINKING,
    TEXT_DELTA,
    TEXT_DONE,
    TEXT_ERROR,
    LIVE_STATE,
    LIVE_USER_TR,
    LIVE_MODEL_TR,
    LIVE_TURN_DONE,
    LIVE_INTERRUPTED,
    LIVE_NOTICE,
    LIVE_ERROR,
    KB_KEY,
    KB_CONN_CHANGED,
};

struct UiEvent {
    UiEvtKind kind;
    int int_val = 0;
    uint32_t req_id = 0;
    uint8_t mod = 0;
    std::string text;
    std::vector<wifi_scan_entry_t> scan_results;
};

static SemaphoreHandle_t s_evt_mutex = nullptr;
static std::deque<UiEvent> s_evt_queue;

static bool is_coalescable_delta(UiEvtKind k)
{
    return k == UiEvtKind::TEXT_DELTA || k == UiEvtKind::LIVE_USER_TR || k == UiEvtKind::LIVE_MODEL_TR;
}

static void push_ui_event(UiEvent&& ev)
{
    if (!s_evt_mutex) return;
    xSemaphoreTake(s_evt_mutex, portMAX_DELAY);
    // Coalesce adjacent streaming text chunks (same kind + same req_id) to avoid queue pressure
    if (is_coalescable_delta(ev.kind) && !s_evt_queue.empty() &&
        s_evt_queue.back().kind == ev.kind &&
        s_evt_queue.back().req_id == ev.req_id &&
        s_evt_queue.back().text.size() < 4096) {
        s_evt_queue.back().text.append(ev.text);
    } else if (!is_coalescable_delta(ev.kind) || s_evt_queue.size() < 200) {
        // Never drop terminal/control/keyboard events; cap only high-volume deltas
        s_evt_queue.push_back(std::move(ev));
    }
    xSemaphoreGive(s_evt_mutex);
}

// ── Hardware & App State ─────────────────────────────────────────────────────
static m5::tab5::m5tab5_component* s_board = nullptr;
static m5::M5Tab5Keyboard* s_kb = nullptr;
static app_config_t s_cfg;
static volatile bool s_kb_connected = false;
static bool s_settings_open = false;
static bool s_power_confirm_open = false;
static bool s_wifi_scanning = false;
static int64_t s_last_status_poll_us = 0;
static float s_orb_phase = 0.0f;

// Battery auto-shutdown (fixed 5 min idle on battery, 30s dim + countdown)
static constexpr int64_t AUTO_SHUTDOWN_IDLE_US = 5LL * 60LL * 1000000LL;
static constexpr int64_t AUTO_DIM_LEAD_US      = 30LL * 1000000LL;
static bool s_on_battery = false;
static bool s_auto_dimmed = false;
static bool s_powering_off = false;
static int64_t s_last_activity_us = 0;
static uint32_t s_prev_lv_inactive_ms = 0;
static int s_last_countdown_sec = -1;

// ── LVGL Widgets ─────────────────────────────────────────────────────────────
// Header
static lv_obj_t* s_tab_live = nullptr;
static lv_obj_t* s_tab_hydro = nullptr;
static lv_obj_t* s_tab_neon = nullptr;
static lv_obj_t* s_lbl_kb = nullptr;
static lv_obj_t* s_lbl_wifi = nullptr;
static lv_obj_t* s_lbl_batt = nullptr;
static lv_obj_t* s_lbl_vol = nullptr;

// Views
static lv_obj_t* s_view_live = nullptr;
static lv_obj_t* s_view_text = nullptr;
static lv_obj_t* s_modal_settings = nullptr;
static lv_obj_t* s_modal_power_confirm = nullptr;
static lv_obj_t* s_modal_auto_off = nullptr;
static lv_obj_t* s_lbl_auto_off_cd = nullptr;

// Live Voice widgets
static lv_obj_t* s_orb_outer = nullptr;
static lv_obj_t* s_orb_inner = nullptr;
static lv_obj_t* s_lbl_orb_icon = nullptr;
static lv_obj_t* s_lbl_live_state = nullptr;
static lv_obj_t* s_lbl_live_sub = nullptr;
static lv_obj_t* s_btn_live_conn = nullptr;
static lv_obj_t* s_lbl_live_conn = nullptr;
static lv_obj_t* s_btn_live_mute = nullptr;
static lv_obj_t* s_lbl_live_mute = nullptr;
static lv_obj_t* s_btn_live_ptt = nullptr;
static lv_obj_t* s_lbl_live_ptt = nullptr;
static lv_obj_t* s_btn_live_echo = nullptr;
static lv_obj_t* s_lbl_live_echo = nullptr;
static lv_obj_t* s_btn_live_search = nullptr;
static lv_obj_t* s_lbl_live_search = nullptr;
static lv_obj_t* s_live_transcript = nullptr;
static lv_obj_t* s_live_input_ta = nullptr;
static lv_obj_t* s_live_active_user_lbl = nullptr;
static lv_obj_t* s_live_active_model_lbl = nullptr;
static std::string s_live_user_buf;
static std::string s_live_model_buf;
static std::string s_live_last_error;

// Text Chat widgets
static lv_obj_t* s_lbl_text_model = nullptr;
static lv_obj_t* s_btn_tool_search = nullptr;
static lv_obj_t* s_btn_tool_url = nullptr;
static lv_obj_t* s_btn_tool_code = nullptr;
static lv_obj_t* s_btn_think = nullptr;
static lv_obj_t* s_lbl_think = nullptr;
static lv_obj_t* s_chat_list = nullptr;
static lv_obj_t* s_chat_input_ta = nullptr;
static lv_obj_t* s_btn_send = nullptr;
static lv_obj_t* s_lbl_send = nullptr;
static lv_obj_t* s_active_ai_lbl = nullptr;
static std::string s_active_ai_buf;
static bool s_active_ai_has_tokens = false;
static bool s_active_ai_truncated = false;
static uint32_t s_active_text_req_id = 0;
static constexpr size_t MAX_DISPLAY_AI_BYTES = 16384;

// Settings Modal widgets
static lv_obj_t* s_set_ssid_ta = nullptr;
static lv_obj_t* s_set_pass_ta = nullptr;
static lv_obj_t* s_set_key_ta = nullptr;
static lv_obj_t* s_set_sysinst_ta = nullptr;
static lv_obj_t* s_set_voice_ta = nullptr;
static lv_obj_t* s_set_focused_ta = nullptr;
static lv_obj_t* s_set_wifi_list = nullptr;
static lv_obj_t* s_set_btn_scan = nullptr;
static lv_obj_t* s_set_lbl_scan = nullptr;
static lv_obj_t* s_set_think_btns[kThinkCount] = {};
static uint16_t s_set_think_idx = 1;
static lv_obj_t* s_set_sl_vol = nullptr;
static lv_obj_t* s_set_lbl_vol_val = nullptr;
static lv_obj_t* s_set_sl_bright = nullptr;
static lv_obj_t* s_set_lbl_bright_val = nullptr;
static lv_obj_t* s_set_lbl_status = nullptr;
static bool s_set_key_visible = false;

// Forward declarations
static void switch_mode(app_mode_t mode);
static void open_settings(bool open);
static void open_power_confirm(bool open);
static void trigger_power_off(void);
static void mark_user_activity(int64_t now_us);
static void trigger_live_toggle(void);
static void trigger_text_send(void);
static void clear_current_chat(void);
static void style_pill_btn(lv_obj_t* btn, uint32_t bg, uint32_t border_col);

// ── Async worker helpers (keep LVGL thread non-blocking) ─────────────────────
static void live_start_worker(void* arg)
{
    (void)arg;
    {
        auto cfg = std::make_unique<app_config_t>();
        app_config_get(cfg.get());
        gemini_live_start(cfg->api_key, cfg->voice_name,
                          static_cast<audio_echo_mode_t>(cfg->echo_mode),
                          cfg->tool_google_search,
                          cfg->system_instruction);
    }
    vTaskDelete(nullptr);
}

static void live_stop_worker(void* arg)
{
    (void)arg;
    gemini_live_stop();
    vTaskDelete(nullptr);
}

static void wifi_scan_worker(void* arg)
{
    (void)arg;
    wifi_scan_entry_t entries[16];
    size_t count = 0;
    esp_err_t err = wifi_manager_scan(entries, 16, &count);

    UiEvent ev;
    ev.kind = UiEvtKind::WIFI_SCAN_DONE;
    ev.int_val = (err == ESP_OK) ? 0 : static_cast<int>(err);
    for (size_t i = 0; i < count; ++i) {
        ev.scan_results.push_back(entries[i]);
    }
    push_ui_event(std::move(ev));
    vTaskDelete(nullptr);
}

static void wifi_connect_worker(void* arg)
{
    (void)arg;
    {
        auto cfg = std::make_unique<app_config_t>();
        app_config_get(cfg.get());
        wifi_manager_connect(cfg->wifi_ssid, cfg->wifi_pass);
    }
    vTaskDelete(nullptr);
}

// ── Callbacks from background subsystems ─────────────────────────────────────
static void on_wifi_state(wifi_state_t st, const char* info, void* user_data)
{
    (void)user_data;
    UiEvent ev;
    ev.kind = UiEvtKind::WIFI_STATE;
    ev.int_val = static_cast<int>(st);
    ev.text = info ? info : "";
    push_ui_event(std::move(ev));
}

static void on_text_event(uint32_t req_id, gemini_text_evt_type_t evt, const char* text, void* user_data)
{
    (void)user_data;
    UiEvent ev;
    ev.req_id = req_id;
    switch (evt) {
        case GEMINI_TEXT_EVT_THINKING: ev.kind = UiEvtKind::TEXT_THINKING; break;
        case GEMINI_TEXT_EVT_DELTA:    ev.kind = UiEvtKind::TEXT_DELTA; break;
        case GEMINI_TEXT_EVT_DONE:     ev.kind = UiEvtKind::TEXT_DONE; break;
        case GEMINI_TEXT_EVT_ERROR:    ev.kind = UiEvtKind::TEXT_ERROR; break;
    }
    ev.text = text ? text : "";
    push_ui_event(std::move(ev));
}

static void on_live_event(gemini_live_evt_type_t evt, gemini_live_state_t st, const char* text, void* user_data)
{
    (void)user_data;
    UiEvent ev;
    ev.int_val = static_cast<int>(st);
    ev.text = text ? text : "";
    switch (evt) {
        case GEMINI_LIVE_EVT_STATE:            ev.kind = UiEvtKind::LIVE_STATE; break;
        case GEMINI_LIVE_EVT_USER_TRANSCRIPT:  ev.kind = UiEvtKind::LIVE_USER_TR; break;
        case GEMINI_LIVE_EVT_MODEL_TRANSCRIPT: ev.kind = UiEvtKind::LIVE_MODEL_TR; break;
        case GEMINI_LIVE_EVT_TURN_COMPLETE:    ev.kind = UiEvtKind::LIVE_TURN_DONE; break;
        case GEMINI_LIVE_EVT_INTERRUPTED:      ev.kind = UiEvtKind::LIVE_INTERRUPTED; break;
        case GEMINI_LIVE_EVT_NOTICE:           ev.kind = UiEvtKind::LIVE_NOTICE; break;
        case GEMINI_LIVE_EVT_ERROR:            ev.kind = UiEvtKind::LIVE_ERROR; break;
    }
    push_ui_event(std::move(ev));
}

static void on_keyboard_event(m5_tab5_key_event_t evt, void* arg)
{
    (void)arg;
    if (evt.type != M5_TAB5_KB_MODE_STRING || evt.str_len == 0) return;
    size_t actual_len = strnlen(evt.str_data, evt.str_len);
    if (actual_len == 0) return;
    UiEvent ev;
    ev.kind = UiEvtKind::KB_KEY;
    ev.mod  = evt.str_modifier;
    ev.text.assign(evt.str_data, actual_len);
    push_ui_event(std::move(ev));
}

// ── Keyboard Hotplug Task ────────────────────────────────────────────────────
static void kb_hotplug_task(void* arg)
{
    (void)arg;
    int fail_cnt = 0;

    while (true) {
        if (!s_kb) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (s_kb->isInitialized()) {
            uint8_t ver = 0;
            if (s_kb->getVersion(&ver) == M5_TAB5_KB_OK) {
                fail_cnt = 0;
                if (!s_kb_connected) {
                    s_kb_connected = true;
                    s_kb->setKeyCallback(on_keyboard_event, nullptr);
                    s_kb->setInterruptConfig(0x07);
                    s_kb->setMode(M5_TAB5_KB_MODE_STRING);
                    s_kb->setRGBMode(M5_TAB5_KB_RGB_MODE_BINDING);
                    UiEvent ev;
                    ev.kind = UiEvtKind::KB_CONN_CHANGED;
                    ev.int_val = 1;
                    push_ui_event(std::move(ev));
                    ESP_LOGI(TAG, "Tab5 Keyboard ready (FW 0x%02X, String mode)", ver);
                }
            } else {
                fail_cnt++;
                if (fail_cnt >= 3 && s_kb_connected) {
                    s_kb_connected = false;
                    s_kb->end();
                    UiEvent ev;
                    ev.kind = UiEvtKind::KB_CONN_CHANGED;
                    ev.int_val = 0;
                    push_ui_event(std::move(ev));
                    ESP_LOGW(TAG, "Tab5 Keyboard disconnected");
                }
            }
            vTaskDelay(pdMS_TO_TICKS(1200));
        } else {
            m5_tab5_kb_err_t err = s_kb->begin(
                I2C_NUM_1, M5_TAB5_KB_DEFAULT_ADDR, M5_TAB5_KB_DEFAULT_SDA, M5_TAB5_KB_DEFAULT_SCL,
                M5_TAB5_KB_I2C_FREQ_400K, M5_TAB5_KB_DEFAULT_INT, M5_TAB5_KB_INT_MODE_HARDWARE);
            if (err == M5_TAB5_KB_OK) {
                s_kb->setKeyCallback(on_keyboard_event, nullptr);
                s_kb->setInterruptConfig(0x07);
                s_kb->setMode(M5_TAB5_KB_MODE_STRING);
                s_kb->setRGBMode(M5_TAB5_KB_RGB_MODE_BINDING);
                s_kb_connected = true;
                fail_cnt = 0;
                UiEvent ev;
                ev.kind = UiEvtKind::KB_CONN_CHANGED;
                ev.int_val = 1;
                push_ui_event(std::move(ev));
                ESP_LOGI(TAG, "Tab5 Keyboard connected via hotplug");
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
}

// ── Chat Bubble Helpers ──────────────────────────────────────────────────────
static lv_obj_t* add_chat_bubble(lv_obj_t* container, const char* sender, const char* text,
                                 bool is_user, uint32_t badge_col)
{
    if (!container) return nullptr;

    // Limit bubble count so PSRAM/LVGL stays fast forever
    while (lv_obj_get_child_count(container) > 48) {
        lv_obj_delete(lv_obj_get_child(container, 0));
    }

    int32_t cont_w = lv_obj_get_content_width(container);
    if (cont_w < 400) {
        cont_w = (container == s_live_transcript) ? 756 : 1214;
    }
    int32_t avail_w = cont_w - 16;  // Reserve scrollbar margin
    if (avail_w < 240) avail_w = 240;

    constexpr int32_t CARD_PAD_TOTAL = 36;  // 16px*2 horizontal pad + 1px*2 border + 2px safety
    int32_t card_w = 0;
    int32_t lbl_w  = 0;

    if (is_user && text && text[0] != '\0') {
        int32_t max_lbl_w = ((avail_w * 80) / 100) - CARD_PAD_TOTAL;
        if (max_lbl_w < 140) max_lbl_w = 140;
        lv_point_t sz = {};
        lv_text_get_size(&sz, text, &s_chat_font, 0, 4, max_lbl_w, LV_TEXT_FLAG_NONE);
        lbl_w = sz.x + 10;
        if (lbl_w < 120) lbl_w = 120;
        if (lbl_w > max_lbl_w) lbl_w = max_lbl_w;
        card_w = lbl_w + CARD_PAD_TOTAL;
    } else {
        // Streaming AI / Live bubbles use explicit bounded width so LVGL wraps every line cleanly
        card_w = (avail_w * 92) / 100;
        lbl_w  = card_w - CARD_PAD_TOTAL;
    }

    lv_obj_t* row = lv_obj_create(container);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, is_user ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_ver(row, 4, 0);
    lv_obj_set_style_pad_right(row, 8, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* card = lv_obj_create(row);
    lv_obj_set_width(card, card_w);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(card, 16, 0);
    lv_obj_set_style_pad_ver(card, 12, 0);
    lv_obj_set_style_pad_row(card, 6, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(is_user ? COL_USER_BUBBLE : COL_AI_BUBBLE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(is_user ? 0x2B4C7E : COL_BORDER), 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    if (sender && sender[0]) {
        lv_obj_t* hdr = lv_label_create(card);
        lv_label_set_text(hdr, sender);
        lv_obj_set_style_text_font(hdr, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(hdr, lv_color_hex(badge_col), 0);
    }

    lv_obj_t* lbl = lv_label_create(card);
    lv_obj_set_style_text_font(lbl, &s_chat_font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_line_space(lbl, 4, 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(lbl, lbl_w);
    lv_obj_set_height(lbl, LV_SIZE_CONTENT);
    lv_label_set_text(lbl, text ? text : "");

    lv_obj_update_layout(container);
    lv_obj_scroll_to_y(container, LV_COORD_MAX, LV_ANIM_OFF);
    return lbl;
}

static void add_system_notice(lv_obj_t* container, const char* text, uint32_t col)
{
    if (!container) return;
    lv_obj_t* lbl = lv_label_create(container);
    lv_label_set_text(lbl, text);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lbl, lv_pct(100));
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(lbl, &s_notice_font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(col), 0);
    lv_obj_set_style_pad_ver(lbl, 6, 0);
    lv_obj_update_layout(container);
    lv_obj_scroll_to_y(container, LV_COORD_MAX, LV_ANIM_OFF);
}

// ── UI State Updaters ────────────────────────────────────────────────────────
static void update_live_controls(void)
{
    gemini_live_state_t st = gemini_live_get_state();
    bool running = (st == GEMINI_LIVE_STATE_CONNECTING ||
                    st == GEMINI_LIVE_STATE_LISTENING ||
                    st == GEMINI_LIVE_STATE_SPEAKING);

    if (s_btn_live_conn && s_lbl_live_conn) {
        if (st == GEMINI_LIVE_STATE_CONNECTING) {
            lv_label_set_text(s_lbl_live_conn, "Cancel");
            style_pill_btn(s_btn_live_conn, COL_AMBER, COL_AMBER);
        } else if (running) {
            lv_label_set_text(s_lbl_live_conn, LV_SYMBOL_CLOSE "  End Voice");
            style_pill_btn(s_btn_live_conn, COL_RED, COL_RED);
        } else {
            lv_label_set_text(s_lbl_live_conn, LV_SYMBOL_AUDIO "  Start Live Voice");
            style_pill_btn(s_btn_live_conn, COL_VIOLET, COL_VIOLET);
        }
    }

    if (s_btn_live_mute && s_lbl_live_mute) {
        bool muted = gemini_live_is_muted();
        lv_label_set_text(s_lbl_live_mute, muted ? LV_SYMBOL_MUTE " Muted" : LV_SYMBOL_VOLUME_MAX " Mic On");
        style_pill_btn(s_btn_live_mute, muted ? 0x5A1E24 : COL_SURFACE_ALT, muted ? COL_RED : COL_BORDER);
    }

    if (s_btn_live_echo && s_lbl_live_echo) {
        uint8_t em = s_cfg.echo_mode;
        if (em > AUDIO_ECHO_OPEN_MIC) em = AUDIO_ECHO_AUTO_GATE;
        lv_label_set_text(s_lbl_live_echo, kEchoLabels[em]);
    }

    if (s_btn_live_search && s_lbl_live_search) {
        bool pending_reconnect = running && (s_cfg.tool_google_search != gemini_live_get_active_google_search());
        if (pending_reconnect) {
            lv_label_set_text(s_lbl_live_search, s_cfg.tool_google_search ? "Search: ON*" : "Search: OFF*");
            style_pill_btn(s_btn_live_search,
                           s_cfg.tool_google_search ? 0x134E4A : COL_SURFACE_ALT,
                           COL_AMBER);
        } else {
            lv_label_set_text(s_lbl_live_search, s_cfg.tool_google_search ? "Search: ON" : "Search: OFF");
            style_pill_btn(s_btn_live_search,
                           s_cfg.tool_google_search ? 0x134E4A : COL_SURFACE_ALT,
                           s_cfg.tool_google_search ? COL_GREEN : COL_BORDER);
        }
    }

    if (s_btn_live_ptt && s_lbl_live_ptt) {
        if (s_cfg.echo_mode == AUDIO_ECHO_PUSH_TO_TALK) {
            bool ptt = gemini_live_is_ptt_active();
            lv_label_set_text(s_lbl_live_ptt, ptt ? "Talking... (Space)" : "Hold / Space to Talk");
            style_pill_btn(s_btn_live_ptt, ptt ? COL_GREEN : COL_SURFACE_ALT, ptt ? COL_GREEN : COL_BORDER);
        } else {
            lv_label_set_text(s_lbl_live_ptt, "Interrupt (Space)");
            style_pill_btn(s_btn_live_ptt, COL_SURFACE_ALT, COL_BORDER);
        }
    }

    if (s_lbl_live_state) {
        switch (st) {
            case GEMINI_LIVE_STATE_IDLE:
                lv_label_set_text(s_lbl_live_state, "Gemini 4 Live");
                lv_obj_set_style_text_color(s_lbl_live_state, lv_color_hex(COL_TEXT), 0);
                break;
            case GEMINI_LIVE_STATE_CONNECTING:
                lv_label_set_text(s_lbl_live_state, "Connecting...");
                lv_obj_set_style_text_color(s_lbl_live_state, lv_color_hex(COL_AMBER), 0);
                break;
            case GEMINI_LIVE_STATE_LISTENING:
                lv_label_set_text(s_lbl_live_state, gemini_live_is_muted() ? "Muted" : "Listening...");
                lv_obj_set_style_text_color(s_lbl_live_state,
                                            lv_color_hex(gemini_live_is_muted() ? COL_RED : COL_CYAN), 0);
                break;
            case GEMINI_LIVE_STATE_SPEAKING:
                lv_label_set_text(s_lbl_live_state, "Gemini Speaking");
                lv_obj_set_style_text_color(s_lbl_live_state, lv_color_hex(COL_VIOLET), 0);
                break;
            case GEMINI_LIVE_STATE_ERROR: {
                const char* err_title = "Connection Error";
                if (!s_live_last_error.empty()) {
                    if (strcasestr(s_live_last_error.c_str(), "voice") != nullptr) {
                        err_title = "Voice Error";
                    } else if (strcasestr(s_live_last_error.c_str(), "setup") != nullptr) {
                        err_title = "Live Setup Error";
                    }
                }
                lv_label_set_text(s_lbl_live_state, err_title);
                lv_obj_set_style_text_color(s_lbl_live_state, lv_color_hex(COL_RED), 0);
                break;
            }
        }
    }

    if (s_lbl_live_sub) {
        char sub[128];
        snprintf(sub, sizeof(sub), "Voice: %s  |  %s",
                 s_cfg.voice_name,
                 audio_manager_headphones_connected() ? "Headphones" : "Speaker + Dual Mic");
        lv_label_set_text(s_lbl_live_sub, sub);
    }
}

static void update_text_controls(void)
{
    bool busy = (s_active_text_req_id != 0) || gemini_text_is_busy();
    if (s_btn_send && s_lbl_send) {
        lv_label_set_text(s_lbl_send, busy ? "Stop" : "Send");
        style_pill_btn(s_btn_send, busy ? COL_RED : COL_BLUE, busy ? COL_RED : COL_BLUE);
    }
    if (s_lbl_text_model) {
        if (s_cfg.active_mode == APP_MODE_HYDROGEN) {
            lv_label_set_text(s_lbl_text_model, "Gemini 4 Hydrogen  (Fast)");
            lv_obj_set_style_text_color(s_lbl_text_model, lv_color_hex(COL_CYAN), 0);
        } else {
            lv_label_set_text(s_lbl_text_model, "Gemini 4 Neon  (Deep Reasoning)");
            lv_obj_set_style_text_color(s_lbl_text_model, lv_color_hex(COL_BLUE), 0);
        }
    }
    if (s_lbl_think) {
        char buf[32];
        snprintf(buf, sizeof(buf), "Think: %s", s_cfg.thinking_level);
        lv_label_set_text(s_lbl_think, buf);
    }
    if (s_btn_tool_search) {
        style_pill_btn(s_btn_tool_search,
                       s_cfg.tool_google_search ? 0x134E4A : COL_SURFACE_ALT,
                       s_cfg.tool_google_search ? COL_GREEN : COL_BORDER);
    }
    if (s_btn_tool_url) {
        style_pill_btn(s_btn_tool_url,
                       s_cfg.tool_url_context ? 0x134E4A : COL_SURFACE_ALT,
                       s_cfg.tool_url_context ? COL_GREEN : COL_BORDER);
    }
    if (s_btn_tool_code) {
        style_pill_btn(s_btn_tool_code,
                       s_cfg.tool_code_exec ? 0x134E4A : COL_SURFACE_ALT,
                       s_cfg.tool_code_exec ? COL_GREEN : COL_BORDER);
    }
}

static void update_header_tabs(void)
{
    style_pill_btn(s_tab_live,
                   s_cfg.active_mode == APP_MODE_LIVE ? COL_VIOLET : COL_SURFACE_ALT,
                   s_cfg.active_mode == APP_MODE_LIVE ? COL_VIOLET : COL_BORDER);
    style_pill_btn(s_tab_hydro,
                   s_cfg.active_mode == APP_MODE_HYDROGEN ? COL_CYAN : COL_SURFACE_ALT,
                   s_cfg.active_mode == APP_MODE_HYDROGEN ? COL_CYAN : COL_BORDER);
    style_pill_btn(s_tab_neon,
                   s_cfg.active_mode == APP_MODE_NEON ? COL_BLUE : COL_SURFACE_ALT,
                   s_cfg.active_mode == APP_MODE_NEON ? COL_BLUE : COL_BORDER);
}

static void update_status_bar(void)
{
    if (s_lbl_kb) {
        lv_label_set_text(s_lbl_kb, s_kb_connected ? LV_SYMBOL_KEYBOARD " KB" : LV_SYMBOL_KEYBOARD " --");
        lv_obj_set_style_text_color(s_lbl_kb, lv_color_hex(s_kb_connected ? COL_GREEN : COL_TEXT_DIM), 0);
    }

    if (s_lbl_wifi) {
        wifi_state_t wst = wifi_manager_get_state();
        if (wst == WIFI_STATE_CONNECTED) {
            int rssi = wifi_manager_get_rssi();
            char buf[48];
            snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %ddBm", rssi);
            lv_label_set_text(s_lbl_wifi, buf);
            lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(COL_GREEN), 0);
        } else if (wst == WIFI_STATE_CONNECTING) {
            lv_label_set_text(s_lbl_wifi, LV_SYMBOL_WIFI " ...");
            lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(COL_AMBER), 0);
        } else {
            lv_label_set_text(s_lbl_wifi, LV_SYMBOL_WIFI " Off");
            lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(COL_RED), 0);
        }
    }

    if (s_lbl_vol) {
        char vbuf[24];
        snprintf(vbuf, sizeof(vbuf), LV_SYMBOL_VOLUME_MAX " %u%%", audio_manager_get_volume());
        lv_label_set_text(s_lbl_vol, vbuf);
    }

    if (s_lbl_batt && s_board) {
        m5::tab5::m5tab5_component::ina226_reading_t r = {};
        if (s_board->ina226_read(&r) == ESP_OK) {
            // INA226 on Tab5: negative current = discharging (on battery), >= 0 = USB powered/charging
            s_on_battery = (r.current_a < -0.05f);
            bool charging = (r.current_a >= 0.05f);
            // NP-F550 2S Li-ion pack: ~6.6V empty .. ~8.35V full
            int pct = static_cast<int>(((r.bus_voltage_v - 6.6f) / (8.35f - 6.6f)) * 100.0f);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            char bbuf[32];
            snprintf(bbuf, sizeof(bbuf), "%s %d%%",
                     charging ? LV_SYMBOL_CHARGE : LV_SYMBOL_BATTERY_FULL, pct);
            lv_label_set_text(s_lbl_batt, bbuf);
            uint32_t bcol = charging ? COL_GREEN : (pct < 20 ? COL_RED : COL_TEXT);
            lv_obj_set_style_text_color(s_lbl_batt, lv_color_hex(bcol), 0);
        }
    }
}

// ── Power Management (5m Battery Auto-Shutdown + 30s Dim + Manual Power Off) ─
static void power_off_worker(void* arg)
{
    (void)arg;
    ESP_LOGI(TAG, "Shutting down M5Stack Tab5...");
    if (gemini_text_is_busy()) {
        gemini_text_cancel();
    }
    if (gemini_live_is_running()) {
        gemini_live_stop();
    }
    if (s_board) {
        s_board->spk_enable(false);
        s_board->set_backlight(0);
        s_board->wlan_power(false);
        vTaskDelay(pdMS_TO_TICKS(100));
        s_board->power_off();
    }
    vTaskDelete(nullptr);
}

static void trigger_power_off(void)
{
    if (s_powering_off) return;
    s_powering_off = true;
    s_power_confirm_open = false;
    if (s_modal_power_confirm) {
        lv_obj_add_flag(s_modal_power_confirm, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_modal_auto_off && s_lbl_auto_off_cd) {
        lv_label_set_text(s_lbl_auto_off_cd, "Powering off...");
        lv_obj_remove_flag(s_modal_auto_off, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_modal_auto_off);
    }
    xTaskCreatePinnedToCore(power_off_worker, "power_off", 4096, nullptr, 6, nullptr, 0);
}

static void open_power_confirm(bool open)
{
    if (s_powering_off) return;
    s_power_confirm_open = open;
    if (!s_modal_power_confirm) return;
    if (open) {
        lv_obj_remove_flag(s_modal_power_confirm, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_modal_power_confirm);
    } else {
        lv_obj_add_flag(s_modal_power_confirm, LV_OBJ_FLAG_HIDDEN);
    }
}

static void mark_user_activity(int64_t now_us)
{
    s_last_activity_us = now_us;
    if (s_auto_dimmed && !s_powering_off) {
        s_auto_dimmed = false;
        s_last_countdown_sec = -1;
        if (s_modal_auto_off) {
            lv_obj_add_flag(s_modal_auto_off, LV_OBJ_FLAG_HIDDEN);
        }
        if (s_board) {
            s_board->set_backlight(s_cfg.brightness);
        }
    }
}

// ── Config Helpers ───────────────────────────────────────────────────────────
static void copy_utf8_safe(char* dst, size_t dst_cap, const char* src)
{
    if (!dst || dst_cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t max_bytes = dst_cap - 1;
    size_t len = strnlen(src, max_bytes);
    // Avoid splitting a multi-byte UTF-8 sequence if truncated
    if (src[len] != '\0' && len > 0) {
        while (len > 0 && (static_cast<unsigned char>(src[len]) & 0xC0) == 0x80) {
            len--;
        }
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool save_cfg_or_revert(const app_config_t& prev, lv_obj_t* notice_container)
{
    esp_err_t err = app_config_save(&s_cfg);
    if (err != ESP_OK) {
        s_cfg = prev;
        if (notice_container) {
            char msg[96];
            snprintf(msg, sizeof(msg), "Failed to save setting (%s)", esp_err_to_name(err));
            add_system_notice(notice_container, msg, COL_RED);
        }
        return false;
    }
    return true;
}

// ── Actions ──────────────────────────────────────────────────────────────────
static void switch_mode(app_mode_t mode)
{
    app_config_t prev = s_cfg;
    s_cfg.active_mode = static_cast<uint8_t>(mode);
    if (app_config_save(&s_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "Failed to persist active_mode");
        (void)prev;
    }

    if (mode == APP_MODE_LIVE) {
        lv_obj_remove_flag(s_view_live, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_view_text, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(s_live_input_ta, LV_STATE_FOCUSED);
        lv_obj_remove_state(s_chat_input_ta, LV_STATE_FOCUSED);
    } else {
        lv_obj_add_flag(s_view_live, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_view_text, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(s_chat_input_ta, LV_STATE_FOCUSED);
        lv_obj_remove_state(s_live_input_ta, LV_STATE_FOCUSED);
    }
    update_header_tabs();
    update_live_controls();
    update_text_controls();
}

static void trigger_live_toggle(void)
{
    if (gemini_live_is_running() || gemini_live_get_state() == GEMINI_LIVE_STATE_CONNECTING) {
        xTaskCreatePinnedToCore(live_stop_worker, "live_stop", 4096, nullptr, 5, nullptr, 0);
        return;
    }
    if (!wifi_manager_is_connected()) {
        add_system_notice(s_live_transcript, "Connect to Wi-Fi first (press Ctrl+S or tap Settings).", COL_AMBER);
        return;
    }
    if (s_cfg.api_key[0] == '\0') {
        add_system_notice(s_live_transcript, "Set your Gemini API key in Settings (Ctrl+S).", COL_AMBER);
        open_settings(true);
        return;
    }
    xTaskCreatePinnedToCore(live_start_worker, "live_start", 6144, nullptr, 5, nullptr, 0);
}

static void trigger_text_send(void)
{
    if (s_active_text_req_id != 0 || gemini_text_is_busy()) {
        gemini_text_cancel();
        return;
    }

    const char* raw = lv_textarea_get_text(s_chat_input_ta);
    if (!raw || raw[0] == '\0') return;
    std::string prompt(raw);
    // Trim whitespace-only
    if (prompt.find_first_not_of(" \t\r\n") == std::string::npos) return;

    if (!wifi_manager_is_connected()) {
        add_system_notice(s_chat_list, "Wi-Fi not connected. Open Settings (Ctrl+S) to connect.", COL_AMBER);
        return;
    }
    if (s_cfg.api_key[0] == '\0') {
        add_system_notice(s_chat_list, "Gemini API key not set. Open Settings (Ctrl+S).", COL_AMBER);
        open_settings(true);
        return;
    }

    lv_textarea_set_text(s_chat_input_ta, "");
    add_chat_bubble(s_chat_list, "You", prompt.c_str(), true, COL_BLUE);

    const char* model_id = (s_cfg.active_mode == APP_MODE_HYDROGEN) ? "gemini-4-hydrogen" : "gemini-4-neon";
    const char* badge    = (s_cfg.active_mode == APP_MODE_HYDROGEN) ? "Gemini 4 Hydrogen" : "Gemini 4 Neon";
    uint32_t badge_col   = (s_cfg.active_mode == APP_MODE_HYDROGEN) ? COL_CYAN : COL_BLUE;

    s_active_ai_buf.clear();
    s_active_ai_has_tokens = false;
    s_active_ai_truncated = false;
    s_active_ai_lbl = add_chat_bubble(s_chat_list, badge, "...", false, badge_col);

    gemini_text_opts_t opts = {};
    opts.model_id              = model_id;
    opts.thinking_level        = s_cfg.thinking_level;
    opts.api_key               = s_cfg.api_key;
    opts.system_instruction    = s_cfg.system_instruction;
    opts.enable_google_search  = s_cfg.tool_google_search;
    opts.enable_url_context    = s_cfg.tool_url_context;
    opts.enable_code_execution = s_cfg.tool_code_exec;

    uint32_t req_id = 0;
    esp_err_t err = gemini_text_send(&opts, prompt.c_str(), &req_id);
    if (err != ESP_OK) {
        if (s_active_ai_lbl) {
            lv_label_set_text(s_active_ai_lbl, "Error: failed to start request");
            lv_obj_set_style_text_color(s_active_ai_lbl, lv_color_hex(COL_RED), 0);
        }
        s_active_ai_lbl = nullptr;
        s_active_text_req_id = 0;
    } else {
        s_active_text_req_id = req_id;
    }
    update_text_controls();
}

static void trigger_live_send_text(void)
{
    const char* raw = lv_textarea_get_text(s_live_input_ta);
    if (!raw || raw[0] == '\0') {
        trigger_live_toggle();
        return;
    }
    std::string prompt(raw);
    if (prompt.find_first_not_of(" \t\r\n") == std::string::npos) {
        lv_textarea_set_text(s_live_input_ta, "");
        trigger_live_toggle();
        return;
    }
    gemini_live_state_t lst = gemini_live_get_state();
    if (lst == GEMINI_LIVE_STATE_CONNECTING) {
        add_system_notice(s_live_transcript, "Still connecting to Gemini 4 Live...", COL_AMBER);
        return;
    }
    if (lst != GEMINI_LIVE_STATE_LISTENING && lst != GEMINI_LIVE_STATE_SPEAKING) {
        add_system_notice(s_live_transcript, "Start Gemini 4 Live first to send a live prompt.", COL_AMBER);
        return;
    }

    esp_err_t serr = gemini_live_send_text(prompt.c_str());
    if (serr != ESP_OK) {
        add_system_notice(s_live_transcript, "Failed to send prompt to Live session.", COL_RED);
        return;
    }

    lv_textarea_set_text(s_live_input_ta, "");
    if (s_live_active_user_lbl && !s_live_user_buf.empty()) {
        lv_label_set_text(s_live_active_user_lbl, s_live_user_buf.c_str());
    }
    s_live_active_user_lbl = nullptr;
    s_live_user_buf.clear();
    add_chat_bubble(s_live_transcript, "You (typed)", prompt.c_str(), true, COL_CYAN);
}

static void clear_current_chat(void)
{
    if (s_cfg.active_mode == APP_MODE_LIVE) {
        lv_obj_clean(s_live_transcript);
        s_live_active_user_lbl = nullptr;
        s_live_active_model_lbl = nullptr;
        s_live_user_buf.clear();
        s_live_model_buf.clear();
        add_system_notice(s_live_transcript, "Transcript cleared. Tap Start Live Voice or press Enter.", COL_TEXT_DIM);
    } else {
        if (s_active_text_req_id != 0 || gemini_text_is_busy()) {
            gemini_text_cancel();
        }
        s_active_text_req_id = 0;
        gemini_text_clear_history();
        lv_obj_clean(s_chat_list);
        s_active_ai_lbl = nullptr;
        s_active_ai_buf.clear();
        s_active_ai_truncated = false;
        add_system_notice(s_chat_list, "New conversation started. Type on the Tab5 keyboard and press Enter.", COL_TEXT_DIM);
        update_text_controls();
    }
}

static void set_settings_focus(lv_obj_t* ta)
{
    lv_obj_t* all[5] = {s_set_ssid_ta, s_set_pass_ta, s_set_key_ta, s_set_sysinst_ta, s_set_voice_ta};
    for (auto* obj : all) {
        if (!obj) continue;
        if (obj == ta) {
            lv_obj_add_state(obj, LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(obj, lv_color_hex(COL_BLUE), 0);
        } else {
            lv_obj_remove_state(obj, LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(obj, lv_color_hex(COL_BORDER), 0);
        }
    }
    s_set_focused_ta = ta;
}

static void update_settings_pills(void)
{
    for (size_t i = 0; i < kThinkCount; ++i) {
        if (!s_set_think_btns[i]) continue;
        bool active = (i == s_set_think_idx);
        style_pill_btn(s_set_think_btns[i], active ? COL_BLUE : COL_SURFACE_ALT, active ? COL_BLUE : COL_BORDER);
    }
}

static void open_settings(bool open)
{
    s_settings_open = open;
    if (open) {
        app_config_get(&s_cfg);
        lv_textarea_set_text(s_set_ssid_ta, s_cfg.wifi_ssid);
        lv_textarea_set_text(s_set_pass_ta, s_cfg.wifi_pass);
        lv_textarea_set_text(s_set_key_ta, s_cfg.api_key);
        lv_textarea_set_text(s_set_sysinst_ta, s_cfg.system_instruction);
        lv_textarea_set_text(s_set_voice_ta, s_cfg.voice_name);

        s_set_think_idx = 1;
        for (size_t i = 0; i < kThinkCount; ++i) {
            if (strcasecmp(s_cfg.thinking_level, kThinkLevels[i]) == 0) s_set_think_idx = static_cast<uint16_t>(i);
        }
        update_settings_pills();

        lv_slider_set_value(s_set_sl_vol, s_cfg.volume, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_set_lbl_vol_val, "%u%%", s_cfg.volume);

        lv_slider_set_value(s_set_sl_bright, s_cfg.brightness, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_set_lbl_bright_val, "%u%%", s_cfg.brightness);

        char ip[32] = "";
        wifi_manager_get_ip(ip, sizeof(ip));
        if (wifi_manager_is_connected()) {
            lv_label_set_text_fmt(s_set_lbl_status, "Wi-Fi Connected (%s)", ip);
            lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_GREEN), 0);
        } else {
            lv_label_set_text(s_set_lbl_status, "Not connected to Wi-Fi");
            lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_TEXT_DIM), 0);
        }

        lv_obj_remove_flag(s_modal_settings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_modal_settings);
        set_settings_focus(s_cfg.wifi_ssid[0] ? s_set_key_ta : s_set_ssid_ta);
    } else {
        lv_obj_add_flag(s_modal_settings, LV_OBJ_FLAG_HIDDEN);
        if (s_cfg.active_mode == APP_MODE_LIVE) {
            lv_obj_add_state(s_live_input_ta, LV_STATE_FOCUSED);
        } else {
            lv_obj_add_state(s_chat_input_ta, LV_STATE_FOCUSED);
        }
    }
}

static void save_settings_from_modal(bool connect_if_disconnected)
{
    std::string old_ssid   = s_cfg.wifi_ssid;
    std::string old_pass   = s_cfg.wifi_pass;
    std::string old_voice  = s_cfg.voice_name;
    std::string old_sysins = s_cfg.system_instruction;

    strncpy(s_cfg.wifi_ssid, lv_textarea_get_text(s_set_ssid_ta), sizeof(s_cfg.wifi_ssid) - 1);
    s_cfg.wifi_ssid[sizeof(s_cfg.wifi_ssid) - 1] = '\0';

    strncpy(s_cfg.wifi_pass, lv_textarea_get_text(s_set_pass_ta), sizeof(s_cfg.wifi_pass) - 1);
    s_cfg.wifi_pass[sizeof(s_cfg.wifi_pass) - 1] = '\0';

    strncpy(s_cfg.api_key, lv_textarea_get_text(s_set_key_ta), sizeof(s_cfg.api_key) - 1);
    s_cfg.api_key[sizeof(s_cfg.api_key) - 1] = '\0';

    copy_utf8_safe(s_cfg.system_instruction, sizeof(s_cfg.system_instruction),
                   lv_textarea_get_text(s_set_sysinst_ta));

    {
        std::string voice_raw = lv_textarea_get_text(s_set_voice_ta);
        size_t start = voice_raw.find_first_not_of(" \t\r\n");
        std::string voice_trimmed;
        if (start != std::string::npos) {
            size_t end = voice_raw.find_last_not_of(" \t\r\n");
            voice_trimmed = voice_raw.substr(start, end - start + 1);
        }
        if (voice_trimmed.empty()) {
            voice_trimmed = "Puck";
        }
        copy_utf8_safe(s_cfg.voice_name, sizeof(s_cfg.voice_name), voice_trimmed.c_str());
        lv_textarea_set_text(s_set_voice_ta, s_cfg.voice_name);
    }

    if (s_set_think_idx < kThinkCount) {
        strncpy(s_cfg.thinking_level, kThinkLevels[s_set_think_idx], sizeof(s_cfg.thinking_level) - 1);
    }

    s_cfg.volume     = static_cast<uint8_t>(lv_slider_get_value(s_set_sl_vol));
    s_cfg.brightness = static_cast<uint8_t>(lv_slider_get_value(s_set_sl_bright));

    esp_err_t save_err = app_config_save(&s_cfg);
    if (save_err != ESP_OK) {
        app_config_get(&s_cfg);
        lv_label_set_text_fmt(s_set_lbl_status, "Save failed: %s", esp_err_to_name(save_err));
        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_RED), 0);
        return;
    }

    audio_manager_set_volume(s_cfg.volume);
    if (s_board) s_board->set_backlight(s_cfg.brightness);

    update_live_controls();
    update_text_controls();
    update_status_bar();

    bool wifi_changed = (old_ssid != s_cfg.wifi_ssid) || (old_pass != s_cfg.wifi_pass);
    bool live_session_changed = gemini_live_is_running() &&
                                ((old_voice != s_cfg.voice_name) || (old_sysins != s_cfg.system_instruction));

    if (s_cfg.wifi_ssid[0] != '\0' && (wifi_changed || (connect_if_disconnected && !wifi_manager_is_connected()))) {
        lv_label_set_text(s_set_lbl_status, "Saved! Connecting to Wi-Fi...");
        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_AMBER), 0);
        xTaskCreatePinnedToCore(wifi_connect_worker, "wifi_conn", 6144, nullptr, 5, nullptr, 0);
    } else if (live_session_changed) {
        lv_label_set_text(s_set_lbl_status, "Saved! (Live voice/prompt applies on reconnect)");
        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_AMBER), 0);
    } else {
        lv_label_set_text(s_set_lbl_status, "Settings saved!");
        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_GREEN), 0);
    }
}

// ── Physical Keyboard Routing ────────────────────────────────────────────────
static void apply_text_edit_key(lv_obj_t* ta, const std::string& key, uint8_t mod)
{
    if (!ta) return;

    if (strcasecmp(key.c_str(), "backspace") == 0) {
        lv_textarea_delete_char(ta);
    } else if (strcasecmp(key.c_str(), "del") == 0) {
        lv_textarea_delete_char_forward(ta);
    } else if (strcasecmp(key.c_str(), "left") == 0) {
        lv_textarea_cursor_left(ta);
    } else if (strcasecmp(key.c_str(), "right") == 0) {
        lv_textarea_cursor_right(ta);
    } else if (key.size() == 1 && (mod & ~(0x02 | 0x20)) == 0) {
        // Accept normal and Shift-modified printable ASCII characters
        unsigned char c = static_cast<unsigned char>(key[0]);
        if (c >= 0x20 && c <= 0x7E) {
            lv_textarea_add_text(ta, key.c_str());
        }
    }
}

static void handle_kb_key(const std::string& key, uint8_t mod)
{
    if (s_powering_off) return;
    if (s_auto_dimmed) {
        // Any keypress wakes from the 30s dim countdown without typing into an input field
        mark_user_activity(esp_timer_get_time());
        return;
    }
    mark_user_activity(esp_timer_get_time());

    if (s_power_confirm_open) {
        if (strcasecmp(key.c_str(), "esc") == 0) {
            open_power_confirm(false);
        } else if (strcasecmp(key.c_str(), "enter") == 0) {
            trigger_power_off();
        }
        return;
    }

    bool ctrl = (mod & 0x01) != 0;
    bool alt  = (mod & 0x04) != 0;

    // Global Ctrl shortcuts
    if (ctrl && !alt && key.size() == 1) {
        char ch = key[0];
        if (ch == '1') { open_settings(false); switch_mode(APP_MODE_LIVE); return; }
        if (ch == '2') { open_settings(false); switch_mode(APP_MODE_HYDROGEN); return; }
        if (ch == '3') { open_settings(false); switch_mode(APP_MODE_NEON); return; }
        if (ch == 's' || ch == 'S') { open_settings(!s_settings_open); return; }
        if (ch == 'n' || ch == 'N' || ch == 'l' || ch == 'L') {
            if (!s_settings_open) clear_current_chat();
            return;
        }
        if (ch == 'm' || ch == 'M') {
            gemini_live_set_muted(!gemini_live_is_muted());
            update_live_controls();
            return;
        }
        if (ch == 't' || ch == 'T') {
            app_config_t prev = s_cfg;
            size_t next = 0;
            for (size_t i = 0; i < kThinkCount; ++i) {
                if (strcasecmp(s_cfg.thinking_level, kThinkLevels[i]) == 0) {
                    next = (i + 1) % kThinkCount;
                    break;
                }
            }
            strncpy(s_cfg.thinking_level, kThinkLevels[next], sizeof(s_cfg.thinking_level) - 1);
            save_cfg_or_revert(prev, s_chat_list);
            update_text_controls();
            return;
        }
        if (ch == '+' || ch == '=') {
            app_config_t prev = s_cfg;
            int v = std::min(100, static_cast<int>(audio_manager_get_volume()) + 10);
            s_cfg.volume = static_cast<uint8_t>(v);
            if (save_cfg_or_revert(prev, nullptr)) {
                audio_manager_set_volume(s_cfg.volume);
            }
            update_status_bar();
            return;
        }
        if (ch == '-') {
            app_config_t prev = s_cfg;
            int v = std::max(0, static_cast<int>(audio_manager_get_volume()) - 10);
            s_cfg.volume = static_cast<uint8_t>(v);
            if (save_cfg_or_revert(prev, nullptr)) {
                audio_manager_set_volume(s_cfg.volume);
            }
            update_status_bar();
            return;
        }
    }

    // Settings Modal Input
    if (s_settings_open) {
        if (strcasecmp(key.c_str(), "esc") == 0) {
            open_settings(false);
            return;
        }
        if (strcasecmp(key.c_str(), "tab") == 0) {
            if (s_set_focused_ta == s_set_ssid_ta) set_settings_focus(s_set_pass_ta);
            else if (s_set_focused_ta == s_set_pass_ta) set_settings_focus(s_set_key_ta);
            else if (s_set_focused_ta == s_set_key_ta) set_settings_focus(s_set_sysinst_ta);
            else if (s_set_focused_ta == s_set_sysinst_ta) set_settings_focus(s_set_voice_ta);
            else set_settings_focus(s_set_ssid_ta);
            return;
        }
        if (strcasecmp(key.c_str(), "enter") == 0) {
            if (s_set_focused_ta == s_set_sysinst_ta) {
                if (ctrl) {
                    save_settings_from_modal(false);
                } else {
                    lv_textarea_add_text(s_set_sysinst_ta, "\n");
                }
            } else if (s_set_focused_ta == s_set_ssid_ta) {
                set_settings_focus(s_set_pass_ta);
            } else if (s_set_focused_ta == s_set_pass_ta) {
                set_settings_focus(s_set_key_ta);
            } else {
                save_settings_from_modal(false);
            }
            return;
        }
        apply_text_edit_key(s_set_focused_ta, key, mod);
        return;
    }

    // Live Voice View Input
    if (s_cfg.active_mode == APP_MODE_LIVE) {
        const char* cur_txt = lv_textarea_get_text(s_live_input_ta);
        bool input_empty = (!cur_txt || cur_txt[0] == '\0');

        if (strcasecmp(key.c_str(), "esc") == 0) {
            if (!input_empty) {
                lv_textarea_set_text(s_live_input_ta, "");
            } else if (gemini_live_is_running()) {
                trigger_live_toggle();
            }
            return;
        }
        if (strcasecmp(key.c_str(), "enter") == 0) {
            trigger_live_send_text();
            return;
        }
        if (key == " " && input_empty && gemini_live_is_running()) {
            if (s_cfg.echo_mode == AUDIO_ECHO_PUSH_TO_TALK) {
                gemini_live_set_ptt_active(!gemini_live_is_ptt_active());
            } else {
                gemini_live_interrupt();
            }
            update_live_controls();
            return;
        }
        if (strcasecmp(key.c_str(), "up") == 0) {
            lv_obj_scroll_by(s_live_transcript, 0, 140, LV_ANIM_ON);
            return;
        }
        if (strcasecmp(key.c_str(), "down") == 0) {
            lv_obj_scroll_by(s_live_transcript, 0, -140, LV_ANIM_ON);
            return;
        }
        apply_text_edit_key(s_live_input_ta, key, mod);
        return;
    }

    // Text Chat View Input (Hydrogen / Neon)
    if (strcasecmp(key.c_str(), "esc") == 0) {
        if (gemini_text_is_busy()) {
            gemini_text_cancel();
        } else {
            lv_textarea_set_text(s_chat_input_ta, "");
        }
        return;
    }
    if (strcasecmp(key.c_str(), "enter") == 0) {
        if (alt) {
            lv_textarea_add_text(s_chat_input_ta, "\n");
        } else {
            trigger_text_send();
        }
        return;
    }
    if (strcasecmp(key.c_str(), "up") == 0) {
        lv_obj_scroll_by(s_chat_list, 0, 140, LV_ANIM_ON);
        return;
    }
    if (strcasecmp(key.c_str(), "down") == 0) {
        lv_obj_scroll_by(s_chat_list, 0, -140, LV_ANIM_ON);
        return;
    }
    apply_text_edit_key(s_chat_input_ta, key, mod);
}

// ── Periodic LVGL Timer (drains UI event queue + animates Live orb) ──────────
static void ui_tick_cb(lv_timer_t* timer)
{
    (void)timer;

    // 1. Drain queued events safely on the LVGL thread
    std::deque<UiEvent> batch;
    xSemaphoreTake(s_evt_mutex, portMAX_DELAY);
    batch.swap(s_evt_queue);
    xSemaphoreGive(s_evt_mutex);

    bool text_delta_dirty = false;
    bool live_user_dirty  = false;
    bool live_model_dirty = false;

    auto flush_live_user = [&]() {
        if (live_user_dirty && s_live_active_user_lbl) {
            lv_label_set_text(s_live_active_user_lbl, s_live_user_buf.c_str());
            lv_obj_update_layout(s_live_transcript);
            lv_obj_scroll_to_y(s_live_transcript, LV_COORD_MAX, LV_ANIM_OFF);
        }
        live_user_dirty = false;
    };

    auto flush_live_model = [&]() {
        if (live_model_dirty && s_live_active_model_lbl) {
            lv_label_set_text(s_live_active_model_lbl, s_live_model_buf.c_str());
            lv_obj_update_layout(s_live_transcript);
            lv_obj_scroll_to_y(s_live_transcript, LV_COORD_MAX, LV_ANIM_OFF);
        }
        live_model_dirty = false;
    };

    for (auto& ev : batch) {
        switch (ev.kind) {
            case UiEvtKind::KB_KEY:
                handle_kb_key(ev.text, ev.mod);
                break;

            case UiEvtKind::KB_CONN_CHANGED:
                update_status_bar();
                break;

            case UiEvtKind::WIFI_STATE:
                update_status_bar();
                if (s_settings_open && s_set_lbl_status) {
                    if (ev.int_val == WIFI_STATE_CONNECTED) {
                        lv_label_set_text_fmt(s_set_lbl_status, "Wi-Fi Connected (%s)", ev.text.c_str());
                        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_GREEN), 0);
                    } else if (ev.int_val == WIFI_STATE_CONNECTING) {
                        lv_label_set_text(s_set_lbl_status, ev.text.c_str());
                        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_AMBER), 0);
                    } else {
                        lv_label_set_text(s_set_lbl_status, ev.text.c_str());
                        lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_RED), 0);
                    }
                }
                break;

            case UiEvtKind::WIFI_SCAN_DONE:
                s_wifi_scanning = false;
                if (s_set_lbl_scan) lv_label_set_text(s_set_lbl_scan, LV_SYMBOL_REFRESH " Scan Wi-Fi");
                if (s_set_wifi_list) {
                    lv_obj_clean(s_set_wifi_list);
                    if (ev.scan_results.empty()) {
                        lv_obj_t* l = lv_label_create(s_set_wifi_list);
                        lv_label_set_text(l, "No networks found");
                        lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT_DIM), 0);
                    } else {
                        for (const auto& ap : ev.scan_results) {
                            lv_obj_t* btn = lv_button_create(s_set_wifi_list);
                            lv_obj_set_width(btn, lv_pct(100));
                            lv_obj_set_height(btn, 40);
                            lv_obj_set_style_bg_color(btn, lv_color_hex(COL_SURFACE_ALT), 0);
                            lv_obj_set_style_radius(btn, 8, 0);
                            lv_obj_set_style_border_width(btn, 1, 0);
                            lv_obj_set_style_border_color(btn, lv_color_hex(COL_BORDER), 0);

                            char* ssid_copy = strdup(ap.ssid);
                            lv_obj_add_event_cb(btn, [](lv_event_t* e) {
                                auto code = lv_event_get_code(e);
                                char* s = static_cast<char*>(lv_event_get_user_data(e));
                                if (code == LV_EVENT_CLICKED && s) {
                                    lv_textarea_set_text(s_set_ssid_ta, s);
                                    set_settings_focus(s_set_pass_ta);
                                } else if (code == LV_EVENT_DELETE && s) {
                                    free(s);
                                }
                            }, LV_EVENT_ALL, ssid_copy);

                            lv_obj_t* lbl = lv_label_create(btn);
                            lv_label_set_text_fmt(lbl, "%s  (%ddBm%s)", ap.ssid, ap.rssi, ap.open ? " Open" : "");
                            lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
                            lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
                            lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 6, 0);
                        }
                    }
                }
                break;

            case UiEvtKind::TEXT_THINKING:
                if (ev.req_id != s_active_text_req_id) break;
                if (s_active_ai_lbl && !s_active_ai_has_tokens) {
                    lv_label_set_text(s_active_ai_lbl, "Thinking...");
                }
                break;

            case UiEvtKind::TEXT_DELTA:
                if (ev.req_id != s_active_text_req_id) break;
                s_active_ai_has_tokens = true;
                if (!s_active_ai_truncated) {
                    if (s_active_ai_buf.size() + ev.text.size() <= MAX_DISPLAY_AI_BYTES) {
                        s_active_ai_buf.append(ev.text);
                    } else {
                        size_t rem = (MAX_DISPLAY_AI_BYTES > s_active_ai_buf.size())
                                         ? (MAX_DISPLAY_AI_BYTES - s_active_ai_buf.size())
                                         : 0;
                        if (rem > 0) {
                            // Step back to a UTF-8 character boundary before truncating
                            size_t take = std::min(rem, ev.text.size());
                            while (take > 0 && (static_cast<unsigned char>(ev.text[take]) & 0xC0) == 0x80) {
                                take--;
                            }
                            if (take > 0) {
                                s_active_ai_buf.append(ev.text, 0, take);
                            }
                        }
                        s_active_ai_buf.append("\n... [display truncated]");
                        s_active_ai_truncated = true;
                    }
                    text_delta_dirty = true;
                }
                break;

            case UiEvtKind::TEXT_DONE:
                if (ev.req_id != s_active_text_req_id) {
                    update_text_controls();
                    break;
                }
                if (s_active_ai_lbl) {
                    if (!s_active_ai_buf.empty()) {
                        lv_label_set_text(s_active_ai_lbl, s_active_ai_buf.c_str());
                    } else if (!ev.text.empty()) {
                        lv_label_set_text(s_active_ai_lbl, ev.text.c_str());
                        lv_obj_set_style_text_color(s_active_ai_lbl, lv_color_hex(COL_AMBER), 0);
                    } else if (!s_active_ai_has_tokens) {
                        lv_label_set_text(s_active_ai_lbl, "(empty response)");
                    }
                    lv_obj_update_layout(s_chat_list);
                    lv_obj_scroll_to_y(s_chat_list, LV_COORD_MAX, LV_ANIM_OFF);
                }
                text_delta_dirty = false;
                s_active_ai_lbl = nullptr;
                s_active_ai_buf.clear();
                s_active_ai_truncated = false;
                s_active_text_req_id = 0;
                update_text_controls();
                break;

            case UiEvtKind::TEXT_ERROR:
                if (ev.req_id != s_active_text_req_id) {
                    update_text_controls();
                    break;
                }
                if (s_active_ai_lbl) {
                    if (!s_active_ai_buf.empty()) {
                        s_active_ai_buf.append("\n\n[Error: ");
                        s_active_ai_buf.append(ev.text);
                        s_active_ai_buf.append("]");
                        lv_label_set_text(s_active_ai_lbl, s_active_ai_buf.c_str());
                    } else {
                        lv_label_set_text(s_active_ai_lbl, ev.text.c_str());
                        lv_obj_set_style_text_color(s_active_ai_lbl, lv_color_hex(COL_RED), 0);
                    }
                    lv_obj_update_layout(s_chat_list);
                    lv_obj_scroll_to_y(s_chat_list, LV_COORD_MAX, LV_ANIM_OFF);
                } else {
                    add_system_notice(s_chat_list, ev.text.c_str(), COL_RED);
                }
                text_delta_dirty = false;
                s_active_ai_lbl = nullptr;
                s_active_ai_buf.clear();
                s_active_ai_truncated = false;
                s_active_text_req_id = 0;
                update_text_controls();
                break;

            case UiEvtKind::LIVE_STATE:
                if (ev.int_val != static_cast<int>(GEMINI_LIVE_STATE_ERROR)) {
                    s_live_last_error.clear();
                }
                update_live_controls();
                break;

            case UiEvtKind::LIVE_USER_TR:
                if (!s_live_active_user_lbl) {
                    flush_live_model();
                    s_live_user_buf.clear();
                    s_live_active_model_lbl = nullptr;
                    s_live_model_buf.clear();
                    s_live_active_user_lbl = add_chat_bubble(s_live_transcript, "You", "", true, COL_CYAN);
                }
                s_live_user_buf.append(ev.text);
                live_user_dirty = true;
                break;

            case UiEvtKind::LIVE_MODEL_TR:
                if (!s_live_active_model_lbl) {
                    flush_live_user();
                    s_live_model_buf.clear();
                    s_live_active_user_lbl = nullptr;
                    s_live_user_buf.clear();
                    s_live_active_model_lbl = add_chat_bubble(s_live_transcript, "Gemini 4 Live", "", false, COL_VIOLET);
                }
                s_live_model_buf.append(ev.text);
                live_model_dirty = true;
                break;

            case UiEvtKind::LIVE_TURN_DONE:
                flush_live_user();
                flush_live_model();
                s_live_active_user_lbl = nullptr;
                s_live_active_model_lbl = nullptr;
                s_live_user_buf.clear();
                s_live_model_buf.clear();
                update_live_controls();
                break;

            case UiEvtKind::LIVE_INTERRUPTED:
                flush_live_model();
                s_live_active_model_lbl = nullptr;
                s_live_model_buf.clear();
                update_live_controls();
                break;

            case UiEvtKind::LIVE_NOTICE:
                flush_live_user();
                flush_live_model();
                add_system_notice(s_live_transcript, ev.text.c_str(), COL_AMBER);
                update_live_controls();
                break;

            case UiEvtKind::LIVE_ERROR:
                flush_live_user();
                flush_live_model();
                s_live_active_user_lbl = nullptr;
                s_live_active_model_lbl = nullptr;
                s_live_user_buf.clear();
                s_live_model_buf.clear();
                s_live_last_error = ev.text;
                add_system_notice(s_live_transcript, ev.text.c_str(), COL_RED);
                update_live_controls();
                break;
        }
    }

    // Coalesced text label updates (1 redraw per frame max)
    if (text_delta_dirty && s_active_ai_lbl) {
        lv_label_set_text(s_active_ai_lbl, s_active_ai_buf.c_str());
        lv_obj_update_layout(s_chat_list);
        lv_obj_scroll_to_y(s_chat_list, LV_COORD_MAX, LV_ANIM_OFF);
    }
    flush_live_user();
    flush_live_model();

    // 2. Animate Live Voice Orb
    if (s_cfg.active_mode == APP_MODE_LIVE && s_orb_outer && s_orb_inner && !s_settings_open) {
        s_orb_phase += 0.14f;
        gemini_live_state_t st = gemini_live_get_state();
        float level = 0.0f;
        uint32_t col = 0x334155;

        if (st == GEMINI_LIVE_STATE_CONNECTING) {
            col = COL_AMBER;
            level = 0.25f + 0.2f * sinf(s_orb_phase * 2.0f);
        } else if (st == GEMINI_LIVE_STATE_LISTENING) {
            col = gemini_live_is_muted() ? COL_RED : COL_CYAN;
            level = gemini_live_is_muted() ? 0.05f : (0.12f + audio_manager_get_mic_level() * 0.88f);
        } else if (st == GEMINI_LIVE_STATE_SPEAKING) {
            col = COL_VIOLET;
            level = 0.18f + audio_manager_get_spk_level() * 0.82f;
        } else if (st == GEMINI_LIVE_STATE_ERROR) {
            col = COL_RED;
            level = 0.0f;
        } else {
            col = 0x2B3A55;
            level = 0.06f + 0.04f * sinf(s_orb_phase * 0.5f);
        }

        int outer_sz = 160 + static_cast<int>(level * 74.0f);
        int inner_sz = 124 + static_cast<int>(level * 30.0f);
        lv_obj_set_size(s_orb_outer, outer_sz, outer_sz);
        lv_obj_set_size(s_orb_inner, inner_sz, inner_sz);
        lv_obj_set_style_bg_color(s_orb_outer, lv_color_hex(col), 0);
        lv_obj_set_style_bg_color(s_orb_inner, lv_color_hex(col), 0);
    }

    // 3. Periodic status bar refresh (every 2s) + Battery auto-shutdown (5m idle, 30s dim)
    int64_t now = esp_timer_get_time();

    uint32_t lv_inact = lv_display_get_inactive_time(nullptr);
    if (lv_inact < s_prev_lv_inactive_ms || lv_inact < 500) {
        mark_user_activity(now);
    }
    s_prev_lv_inactive_ms = lv_inact;

    if (now - s_last_status_poll_us >= 2000000) {
        s_last_status_poll_us = now;
        update_status_bar();
        if (s_cfg.active_mode == APP_MODE_LIVE) {
            update_live_controls();
        }
    }

    if (!s_powering_off) {
        bool active_session = gemini_live_is_running() || (s_active_text_req_id != 0) || gemini_text_is_busy();
        if (!s_on_battery || active_session) {
            mark_user_activity(now);
        } else {
            int64_t idle_us = now - s_last_activity_us;
            if (idle_us >= AUTO_SHUTDOWN_IDLE_US) {
                trigger_power_off();
            } else if (idle_us >= (AUTO_SHUTDOWN_IDLE_US - AUTO_DIM_LEAD_US)) {
                int rem_sec = static_cast<int>((AUTO_SHUTDOWN_IDLE_US - idle_us + 999999LL) / 1000000LL);
                if (rem_sec < 1) rem_sec = 1;
                if (!s_auto_dimmed) {
                    s_auto_dimmed = true;
                    if (s_board) {
                        uint8_t dim_lvl = std::min<uint8_t>(15, s_cfg.brightness);
                        s_board->set_backlight(dim_lvl);
                    }
                    if (s_modal_auto_off) {
                        lv_obj_remove_flag(s_modal_auto_off, LV_OBJ_FLAG_HIDDEN);
                        lv_obj_move_foreground(s_modal_auto_off);
                    }
                }
                if (rem_sec != s_last_countdown_sec && s_lbl_auto_off_cd) {
                    s_last_countdown_sec = rem_sec;
                    lv_label_set_text_fmt(s_lbl_auto_off_cd, "Shutting down in %ds (on battery)", rem_sec);
                }
            }
        }
    }
}

// ── Style Helpers ────────────────────────────────────────────────────────────
static void style_pill_btn(lv_obj_t* btn, uint32_t bg, uint32_t border_col)
{
    if (!btn) return;
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(border_col), 0);
    lv_obj_set_style_radius(btn, 12, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
}

static lv_obj_t* make_btn(lv_obj_t* parent, const char* txt, int w, int h,
                          uint32_t bg, uint32_t border, const lv_font_t* font,
                          lv_obj_t** out_lbl = nullptr)
{
    lv_obj_t* btn = lv_button_create(parent);
    if (w > 0) lv_obj_set_width(btn, w);
    if (h > 0) lv_obj_set_height(btn, h);
    style_pill_btn(btn, bg, border);

    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static lv_obj_t* make_textarea(lv_obj_t* parent, const char* placeholder, int w, int h, bool one_line)
{
    lv_obj_t* ta = lv_textarea_create(parent);
    lv_obj_set_size(ta, w, h);
    lv_textarea_set_one_line(ta, one_line);
    lv_textarea_set_placeholder_text(ta, placeholder);
    lv_obj_set_style_bg_color(ta, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ta, 2, 0);
    lv_obj_set_style_border_color(ta, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(ta, 12, 0);
    lv_obj_set_style_text_font(ta, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(COL_TEXT_DIM), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_pad_hor(ta, 14, 0);
    lv_obj_set_style_pad_ver(ta, 10, 0);
    lv_obj_set_style_bg_color(ta, lv_color_hex(COL_BLUE), LV_PART_CURSOR);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_CURSOR);
    return ta;
}

// ── Build UI Screens ─────────────────────────────────────────────────────────
static void build_header(lv_obj_t* scr)
{
    lv_obj_t* hdr = lv_obj_create(scr);
    lv_obj_set_size(hdr, 1280, 68);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(hdr, 0, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hdr, 1, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(hdr, 0, 0);
    lv_obj_set_style_pad_hor(hdr, 16, 0);
    lv_obj_set_style_pad_ver(hdr, 8, 0);
    lv_obj_remove_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    // Left: Brand + Mode Tabs
    lv_obj_t* left = lv_obj_create(hdr);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, LV_SIZE_CONTENT, 50);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 10, 0);

    lv_obj_t* brand = lv_label_create(left);
    lv_label_set_text(brand, "GEMINI 4");
    lv_obj_set_style_text_font(brand, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(brand, lv_color_hex(COL_BLUE), 0);
    lv_obj_set_style_pad_right(brand, 12, 0);

    s_tab_live = make_btn(left, LV_SYMBOL_AUDIO " Live Voice", 175, 44, COL_VIOLET, COL_VIOLET, &lv_font_montserrat_18);
    lv_obj_add_event_cb(s_tab_live, [](lv_event_t*) { switch_mode(APP_MODE_LIVE); }, LV_EVENT_CLICKED, nullptr);

    s_tab_hydro = make_btn(left, "Hydrogen", 145, 44, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_18);
    lv_obj_add_event_cb(s_tab_hydro, [](lv_event_t*) { switch_mode(APP_MODE_HYDROGEN); }, LV_EVENT_CLICKED, nullptr);

    s_tab_neon = make_btn(left, "Neon", 125, 44, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_18);
    lv_obj_add_event_cb(s_tab_neon, [](lv_event_t*) { switch_mode(APP_MODE_NEON); }, LV_EVENT_CLICKED, nullptr);

    // Right: Status badges + Settings + Power Off button
    lv_obj_t* right = lv_obj_create(hdr);
    lv_obj_remove_style_all(right);
    lv_obj_set_size(right, LV_SIZE_CONTENT, 50);
    lv_obj_align(right, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(right, 12, 0);

    s_lbl_kb = lv_label_create(right);
    lv_label_set_text(s_lbl_kb, LV_SYMBOL_KEYBOARD " --");
    lv_obj_set_style_text_font(s_lbl_kb, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_kb, lv_color_hex(COL_TEXT_DIM), 0);

    s_lbl_wifi = lv_label_create(right);
    lv_label_set_text(s_lbl_wifi, LV_SYMBOL_WIFI " ...");
    lv_obj_set_style_text_font(s_lbl_wifi, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(COL_AMBER), 0);

    s_lbl_vol = lv_label_create(right);
    lv_label_set_text(s_lbl_vol, LV_SYMBOL_VOLUME_MAX " 80%");
    lv_obj_set_style_text_font(s_lbl_vol, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_vol, lv_color_hex(COL_TEXT), 0);

    s_lbl_batt = lv_label_create(right);
    lv_label_set_text(s_lbl_batt, LV_SYMBOL_BATTERY_FULL " --%");
    lv_obj_set_style_text_font(s_lbl_batt, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_batt, lv_color_hex(COL_TEXT), 0);

    lv_obj_t* btn_set = make_btn(right, LV_SYMBOL_SETTINGS " Settings", 132, 42, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16);
    lv_obj_add_event_cb(btn_set, [](lv_event_t*) { open_settings(!s_settings_open); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* btn_pwr = make_btn(right, LV_SYMBOL_POWER, 44, 42, 0x4A1820, COL_RED, &lv_font_montserrat_18);
    lv_obj_add_event_cb(btn_pwr, [](lv_event_t*) { open_power_confirm(true); }, LV_EVENT_CLICKED, nullptr);
}

static void build_live_view(lv_obj_t* scr)
{
    s_view_live = lv_obj_create(scr);
    lv_obj_remove_style_all(s_view_live);
    lv_obj_set_size(s_view_live, 1280, 652);
    lv_obj_align(s_view_live, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_pad_all(s_view_live, 16, 0);
    lv_obj_set_flex_flow(s_view_live, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_view_live, 16, 0);

    // Left Control & Visualizer Panel
    lv_obj_t* left = lv_obj_create(s_view_live);
    lv_obj_set_size(left, 420, 620);
    lv_obj_set_style_bg_color(left, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(left, 1, 0);
    lv_obj_set_style_border_color(left, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(left, 18, 0);
    lv_obj_set_style_pad_all(left, 18, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);

    // Status Title
    lv_obj_t* top_info = lv_obj_create(left);
    lv_obj_remove_style_all(top_info);
    lv_obj_set_size(top_info, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top_info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(top_info, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(top_info, 4, 0);

    s_lbl_live_state = lv_label_create(top_info);
    lv_label_set_text(s_lbl_live_state, "Gemini 4 Live");
    lv_obj_set_style_text_font(s_lbl_live_state, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_lbl_live_state, lv_color_hex(COL_TEXT), 0);

    s_lbl_live_sub = lv_label_create(top_info);
    lv_label_set_text(s_lbl_live_sub, "Voice: Puck  |  Speaker + Dual Mic");
    lv_obj_set_style_text_font(s_lbl_live_sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_live_sub, lv_color_hex(COL_TEXT_DIM), 0);

    // Animated Orb Stage (clickable to start/stop)
    lv_obj_t* orb_stage = lv_obj_create(left);
    lv_obj_remove_style_all(orb_stage);
    lv_obj_set_size(orb_stage, 240, 240);
    lv_obj_add_flag(orb_stage, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(orb_stage, [](lv_event_t*) { trigger_live_toggle(); }, LV_EVENT_CLICKED, nullptr);

    s_orb_outer = lv_obj_create(orb_stage);
    lv_obj_remove_style_all(s_orb_outer);
    lv_obj_set_size(s_orb_outer, 170, 170);
    lv_obj_center(s_orb_outer);
    lv_obj_set_style_radius(s_orb_outer, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_orb_outer, lv_color_hex(0x2B3A55), 0);
    lv_obj_set_style_bg_opa(s_orb_outer, LV_OPA_30, 0);
    lv_obj_remove_flag(s_orb_outer, LV_OBJ_FLAG_CLICKABLE);

    s_orb_inner = lv_obj_create(orb_stage);
    lv_obj_remove_style_all(s_orb_inner);
    lv_obj_set_size(s_orb_inner, 128, 128);
    lv_obj_center(s_orb_inner);
    lv_obj_set_style_radius(s_orb_inner, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_orb_inner, lv_color_hex(COL_VIOLET), 0);
    lv_obj_set_style_bg_opa(s_orb_inner, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_orb_inner, LV_OBJ_FLAG_CLICKABLE);

    s_lbl_orb_icon = lv_label_create(s_orb_inner);
    lv_label_set_text(s_lbl_orb_icon, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(s_lbl_orb_icon, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(s_lbl_orb_icon, lv_color_hex(COL_TEXT), 0);
    lv_obj_center(s_lbl_orb_icon);

    // Action Buttons
    lv_obj_t* btns = lv_obj_create(left);
    lv_obj_remove_style_all(btns);
    lv_obj_set_size(btns, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(btns, 10, 0);

    s_btn_live_conn = make_btn(btns, LV_SYMBOL_AUDIO "  Start Live Voice", 382, 56,
                               COL_VIOLET, COL_VIOLET, &lv_font_montserrat_20, &s_lbl_live_conn);
    lv_obj_add_event_cb(s_btn_live_conn, [](lv_event_t*) { trigger_live_toggle(); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* row2 = lv_obj_create(btns);
    lv_obj_remove_style_all(row2);
    lv_obj_set_size(row2, 382, 48);
    lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row2, 10, 0);

    s_btn_live_mute = make_btn(row2, LV_SYMBOL_VOLUME_MAX " Mic On", 186, 46,
                               COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16, &s_lbl_live_mute);
    lv_obj_add_event_cb(s_btn_live_mute, [](lv_event_t*) {
        gemini_live_set_muted(!gemini_live_is_muted());
        update_live_controls();
    }, LV_EVENT_CLICKED, nullptr);

    s_btn_live_ptt = make_btn(row2, "Interrupt (Space)", 186, 46,
                              COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16, &s_lbl_live_ptt);
    lv_obj_add_event_cb(s_btn_live_ptt, [](lv_event_t* e) {
        auto code = lv_event_get_code(e);
        if (s_cfg.echo_mode == AUDIO_ECHO_PUSH_TO_TALK) {
            if (code == LV_EVENT_PRESSED) { gemini_live_set_ptt_active(true); update_live_controls(); }
            else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
                gemini_live_set_ptt_active(false);
                update_live_controls();
            }
        } else if (code == LV_EVENT_CLICKED) {
            gemini_live_interrupt();
        }
    }, LV_EVENT_ALL, nullptr);

    lv_obj_t* row3 = lv_obj_create(btns);
    lv_obj_remove_style_all(row3);
    lv_obj_set_size(row3, 382, 46);
    lv_obj_set_flex_flow(row3, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row3, 10, 0);

    s_btn_live_echo = make_btn(row3, "Auto Gate", 216, 44,
                               COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16, &s_lbl_live_echo);
    lv_obj_add_event_cb(s_btn_live_echo, [](lv_event_t*) {
        app_config_t prev = s_cfg;
        s_cfg.echo_mode = (s_cfg.echo_mode + 1) % 3;
        if (save_cfg_or_revert(prev, s_live_transcript)) {
            gemini_live_set_echo_mode(static_cast<audio_echo_mode_t>(s_cfg.echo_mode));
        }
        update_live_controls();
    }, LV_EVENT_CLICKED, nullptr);

    s_btn_live_search = make_btn(row3, "Search: ON", 156, 44,
                                 0x134E4A, COL_GREEN, &lv_font_montserrat_16, &s_lbl_live_search);
    lv_obj_add_event_cb(s_btn_live_search, [](lv_event_t*) {
        app_config_t prev = s_cfg;
        s_cfg.tool_google_search = !s_cfg.tool_google_search;
        if (save_cfg_or_revert(prev, s_live_transcript) && gemini_live_is_running()) {
            add_system_notice(s_live_transcript,
                              s_cfg.tool_google_search
                                  ? "Google Search enabled (reconnect Live session to apply)."
                                  : "Google Search disabled (reconnect Live session to apply).",
                              COL_AMBER);
        }
        update_live_controls();
        update_text_controls();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* hint = lv_label_create(left);
    lv_label_set_text(hint, "Enter: Start/Send  |  Space: Interrupt/PTT  |  Ctrl+M: Mute");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(COL_TEXT_DIM), 0);

    // Right Panel: Live Transcript + Quick-Type Bar
    lv_obj_t* right = lv_obj_create(s_view_live);
    lv_obj_set_size(right, 812, 620);
    lv_obj_set_style_bg_color(right, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(right, 1, 0);
    lv_obj_set_style_border_color(right, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(right, 18, 0);
    lv_obj_set_style_pad_all(right, 14, 0);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(right, 10, 0);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* tr_hdr = lv_obj_create(right);
    lv_obj_remove_style_all(tr_hdr);
    lv_obj_set_size(tr_hdr, lv_pct(100), 34);

    lv_obj_t* tr_title = lv_label_create(tr_hdr);
    lv_label_set_text(tr_title, "Live Voice Transcript");
    lv_obj_set_style_text_font(tr_title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(tr_title, lv_color_hex(COL_TEXT_DIM), 0);
    lv_obj_align(tr_title, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t* btn_clr = make_btn(tr_hdr, LV_SYMBOL_TRASH " Clear", 104, 34, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_14);
    lv_obj_align(btn_clr, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(btn_clr, [](lv_event_t*) { clear_current_chat(); }, LV_EVENT_CLICKED, nullptr);

    s_live_transcript = lv_obj_create(right);
    lv_obj_set_size(s_live_transcript, lv_pct(100), 480);
    lv_obj_set_style_bg_color(s_live_transcript, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_border_width(s_live_transcript, 1, 0);
    lv_obj_set_style_border_color(s_live_transcript, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(s_live_transcript, 12, 0);
    lv_obj_set_style_pad_all(s_live_transcript, 12, 0);
    lv_obj_set_flex_flow(s_live_transcript, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_live_transcript, 6, 0);
    lv_obj_set_scroll_dir(s_live_transcript, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_live_transcript, LV_SCROLLBAR_MODE_AUTO);

    add_system_notice(s_live_transcript,
                      "Tap Start Live Voice (or press Enter) to talk with Gemini 4 Live.\n"
                      "You can also type below while connected to ask Gemini out loud.",
                      COL_TEXT_DIM);

    // Quick-type row inside Live View
    lv_obj_t* live_in_row = lv_obj_create(right);
    lv_obj_remove_style_all(live_in_row);
    lv_obj_set_size(live_in_row, lv_pct(100), 56);
    lv_obj_set_flex_flow(live_in_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(live_in_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(live_in_row, 10, 0);

    s_live_input_ta = make_textarea(live_in_row, "Type to speak into Live session, or press Enter to connect...", 654, 54, true);

    lv_obj_t* btn_lsend = make_btn(live_in_row, "Send", 118, 54, COL_VIOLET, COL_VIOLET, &lv_font_montserrat_18);
    lv_obj_add_event_cb(btn_lsend, [](lv_event_t*) { trigger_live_send_text(); }, LV_EVENT_CLICKED, nullptr);
}

static void build_text_view(lv_obj_t* scr)
{
    s_view_text = lv_obj_create(scr);
    lv_obj_remove_style_all(s_view_text);
    lv_obj_set_size(s_view_text, 1280, 652);
    lv_obj_align(s_view_text, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_pad_hor(s_view_text, 18, 0);
    lv_obj_set_style_pad_ver(s_view_text, 12, 0);
    lv_obj_set_flex_flow(s_view_text, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_view_text, 10, 0);

    // Sub-header: Active model + Thinking level + New Chat
    lv_obj_t* sub = lv_obj_create(s_view_text);
    lv_obj_remove_style_all(sub);
    lv_obj_set_size(sub, lv_pct(100), 42);

    s_lbl_text_model = lv_label_create(sub);
    lv_label_set_text(s_lbl_text_model, "Gemini 4 Hydrogen  (Fast)");
    lv_obj_set_style_text_font(s_lbl_text_model, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_lbl_text_model, lv_color_hex(COL_CYAN), 0);
    lv_obj_align(s_lbl_text_model, LV_ALIGN_LEFT_MID, 4, 0);

    lv_obj_t* sub_r = lv_obj_create(sub);
    lv_obj_remove_style_all(sub_r);
    lv_obj_set_size(sub_r, LV_SIZE_CONTENT, 40);
    lv_obj_align(sub_r, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_flex_flow(sub_r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(sub_r, 8, 0);

    s_btn_tool_search = make_btn(sub_r, "Search", 94, 38, 0x134E4A, COL_GREEN, &lv_font_montserrat_16);
    lv_obj_add_event_cb(s_btn_tool_search, [](lv_event_t*) {
        app_config_t prev = s_cfg;
        s_cfg.tool_google_search = !s_cfg.tool_google_search;
        save_cfg_or_revert(prev, s_chat_list);
        update_text_controls();
        update_live_controls();
    }, LV_EVENT_CLICKED, nullptr);

    s_btn_tool_url = make_btn(sub_r, "URL", 72, 38, 0x134E4A, COL_GREEN, &lv_font_montserrat_16);
    lv_obj_add_event_cb(s_btn_tool_url, [](lv_event_t*) {
        app_config_t prev = s_cfg;
        s_cfg.tool_url_context = !s_cfg.tool_url_context;
        save_cfg_or_revert(prev, s_chat_list);
        update_text_controls();
    }, LV_EVENT_CLICKED, nullptr);

    s_btn_tool_code = make_btn(sub_r, "Code", 82, 38, 0x134E4A, COL_GREEN, &lv_font_montserrat_16);
    lv_obj_add_event_cb(s_btn_tool_code, [](lv_event_t*) {
        app_config_t prev = s_cfg;
        s_cfg.tool_code_exec = !s_cfg.tool_code_exec;
        save_cfg_or_revert(prev, s_chat_list);
        update_text_controls();
    }, LV_EVENT_CLICKED, nullptr);

    s_btn_think = make_btn(sub_r, "Think: medium", 154, 38, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16, &s_lbl_think);
    lv_obj_add_event_cb(s_btn_think, [](lv_event_t*) {
        app_config_t prev = s_cfg;
        size_t next = 0;
        for (size_t i = 0; i < kThinkCount; ++i) {
            if (strcasecmp(s_cfg.thinking_level, kThinkLevels[i]) == 0) {
                next = (i + 1) % kThinkCount;
                break;
            }
        }
        strncpy(s_cfg.thinking_level, kThinkLevels[next], sizeof(s_cfg.thinking_level) - 1);
        save_cfg_or_revert(prev, s_chat_list);
        update_text_controls();
    }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* btn_new = make_btn(sub_r, LV_SYMBOL_PLUS " New", 98, 38, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16);
    lv_obj_add_event_cb(btn_new, [](lv_event_t*) { clear_current_chat(); }, LV_EVENT_CLICKED, nullptr);

    // Chat History Scroll Area
    s_chat_list = lv_obj_create(s_view_text);
    lv_obj_set_size(s_chat_list, lv_pct(100), 478);
    lv_obj_set_style_bg_color(s_chat_list, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(s_chat_list, 1, 0);
    lv_obj_set_style_border_color(s_chat_list, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(s_chat_list, 16, 0);
    lv_obj_set_style_pad_all(s_chat_list, 14, 0);
    lv_obj_set_flex_flow(s_chat_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_chat_list, 6, 0);
    lv_obj_set_scroll_dir(s_chat_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_chat_list, LV_SCROLLBAR_MODE_AUTO);

    add_system_notice(s_chat_list,
                      "Ready! Type on the M5Tab5 Keyboard and press Enter to chat with Gemini 4.\n"
                      "Ctrl+1: Live Voice  |  Ctrl+2: Hydrogen  |  Ctrl+3: Neon  |  Ctrl+N: New Chat  |  Ctrl+S: Settings",
                      COL_TEXT_DIM);

    // Prompt Input Row
    lv_obj_t* in_row = lv_obj_create(s_view_text);
    lv_obj_remove_style_all(in_row);
    lv_obj_set_size(in_row, lv_pct(100), 66);
    lv_obj_set_flex_flow(in_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(in_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(in_row, 12, 0);

    s_chat_input_ta = make_textarea(in_row, "Ask Gemini anything... (Enter to send, Alt+Enter for newline)", 1094, 64, false);
    lv_obj_add_state(s_chat_input_ta, LV_STATE_FOCUSED);

    s_btn_send = make_btn(in_row, "Send", 136, 64, COL_BLUE, COL_BLUE, &lv_font_montserrat_20, &s_lbl_send);
    lv_obj_add_event_cb(s_btn_send, [](lv_event_t*) { trigger_text_send(); }, LV_EVENT_CLICKED, nullptr);

    // Shortcut bar
    lv_obj_t* sh = lv_label_create(s_view_text);
    lv_label_set_text(sh, "Enter: Send  |  Up/Down: Scroll  |  Ctrl+1/2/3: Switch Model  |  Ctrl+T: Thinking  |  Ctrl+/-: Volume  |  Ctrl+S: Settings");
    lv_obj_set_style_text_font(sh, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sh, lv_color_hex(COL_TEXT_DIM), 0);
}

static void build_settings_modal(lv_obj_t* scr)
{
    s_modal_settings = lv_obj_create(scr);
    lv_obj_set_size(s_modal_settings, 1280, 720);
    lv_obj_align(s_modal_settings, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_modal_settings, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_modal_settings, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_modal_settings, 0, 0);
    lv_obj_set_style_radius(s_modal_settings, 0, 0);
    lv_obj_add_flag(s_modal_settings, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_modal_settings, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* card = lv_obj_create(s_modal_settings);
    lv_obj_set_size(card, 1140, 656);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 12, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    // Modal Header
    lv_obj_t* hdr = lv_obj_create(card);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, lv_pct(100), 42);
    lv_obj_remove_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* title = lv_label_create(hdr);
    lv_label_set_text(title, LV_SYMBOL_SETTINGS "  Settings  (Tab: Next Field  |  Esc: Close)");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* btn_close = make_btn(hdr, LV_SYMBOL_CLOSE " Close", 116, 40, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16);
    lv_obj_align(btn_close, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(btn_close, [](lv_event_t*) { open_settings(false); }, LV_EVENT_CLICKED, nullptr);

    // Two Columns
    lv_obj_t* cols = lv_obj_create(card);
    lv_obj_remove_style_all(cols);
    lv_obj_set_size(cols, lv_pct(100), 494);
    lv_obj_set_flex_flow(cols, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(cols, 24, 0);
    lv_obj_remove_flag(cols, LV_OBJ_FLAG_SCROLLABLE);

    // Left Column: Wi-Fi + Nearby Networks
    lv_obj_t* col_l = lv_obj_create(cols);
    lv_obj_remove_style_all(col_l);
    lv_obj_set_size(col_l, 534, 492);
    lv_obj_set_flex_flow(col_l, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col_l, 8, 0);
    lv_obj_remove_flag(col_l, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* l1 = lv_label_create(col_l);
    lv_label_set_text(l1, "Wi-Fi Network (SSID)");
    lv_obj_set_style_text_font(l1, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l1, lv_color_hex(COL_TEXT_DIM), 0);

    s_set_ssid_ta = make_textarea(col_l, "Wi-Fi SSID...", 530, 48, true);
    lv_obj_add_event_cb(s_set_ssid_ta, [](lv_event_t*) { set_settings_focus(s_set_ssid_ta); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* l2 = lv_label_create(col_l);
    lv_label_set_text(l2, "Wi-Fi Password");
    lv_obj_set_style_text_font(l2, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l2, lv_color_hex(COL_TEXT_DIM), 0);

    s_set_pass_ta = make_textarea(col_l, "Wi-Fi Password...", 530, 48, true);
    lv_textarea_set_password_mode(s_set_pass_ta, true);
    lv_obj_add_event_cb(s_set_pass_ta, [](lv_event_t*) { set_settings_focus(s_set_pass_ta); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* scan_row = lv_obj_create(col_l);
    lv_obj_remove_style_all(scan_row);
    lv_obj_set_size(scan_row, 530, 40);
    lv_obj_set_flex_flow(scan_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(scan_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t* lscan = lv_label_create(scan_row);
    lv_label_set_text(lscan, "Nearby Networks");
    lv_obj_set_style_text_font(lscan, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lscan, lv_color_hex(COL_TEXT_DIM), 0);

    s_set_btn_scan = make_btn(scan_row, LV_SYMBOL_REFRESH " Scan Wi-Fi", 156, 36,
                              COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16, &s_set_lbl_scan);
    lv_obj_add_event_cb(s_set_btn_scan, [](lv_event_t*) {
        if (s_wifi_scanning) return;
        s_wifi_scanning = true;
        lv_label_set_text(s_set_lbl_scan, "Scanning...");
        xTaskCreatePinnedToCore(wifi_scan_worker, "wifi_scan", 4096, nullptr, 4, nullptr, 0);
    }, LV_EVENT_CLICKED, nullptr);

    s_set_wifi_list = lv_obj_create(col_l);
    lv_obj_set_size(s_set_wifi_list, 530, 268);
    lv_obj_set_style_bg_color(s_set_wifi_list, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_border_width(s_set_wifi_list, 1, 0);
    lv_obj_set_style_border_color(s_set_wifi_list, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_radius(s_set_wifi_list, 12, 0);
    lv_obj_set_style_pad_all(s_set_wifi_list, 8, 0);
    lv_obj_set_flex_flow(s_set_wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_set_wifi_list, 6, 0);

    lv_obj_t* scan_hint = lv_label_create(s_set_wifi_list);
    lv_label_set_text(scan_hint, "Tap Scan Wi-Fi to browse nearby networks");
    lv_obj_set_style_text_font(scan_hint, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(scan_hint, lv_color_hex(COL_TEXT_DIM), 0);

    // Right Column: Gemini API Key, Optional System Instruction, Voice/Thinking, Volume, Brightness
    lv_obj_t* col_r = lv_obj_create(cols);
    lv_obj_remove_style_all(col_r);
    lv_obj_set_size(col_r, 534, 492);
    lv_obj_set_flex_flow(col_r, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col_r, 6, 0);
    lv_obj_remove_flag(col_r, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* key_hdr = lv_obj_create(col_r);
    lv_obj_remove_style_all(key_hdr);
    lv_obj_set_size(key_hdr, 530, 28);
    lv_obj_remove_flag(key_hdr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* l3 = lv_label_create(key_hdr);
    lv_label_set_text(l3, "Gemini API Key");
    lv_obj_set_style_text_font(l3, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l3, lv_color_hex(COL_TEXT_DIM), 0);
    lv_obj_align(l3, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* btn_eye = make_btn(key_hdr, "Show / Hide", 120, 26, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_14);
    lv_obj_align(btn_eye, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(btn_eye, [](lv_event_t*) {
        s_set_key_visible = !s_set_key_visible;
        lv_textarea_set_password_mode(s_set_key_ta, !s_set_key_visible);
    }, LV_EVENT_CLICKED, nullptr);

    s_set_key_ta = make_textarea(col_r, "AIza...", 530, 44, true);
    lv_textarea_set_password_mode(s_set_key_ta, true);
    lv_obj_add_event_cb(s_set_key_ta, [](lv_event_t*) { set_settings_focus(s_set_key_ta); }, LV_EVENT_CLICKED, nullptr);

    // Optional System Instruction
    lv_obj_t* sys_hdr = lv_obj_create(col_r);
    lv_obj_remove_style_all(sys_hdr);
    lv_obj_set_size(sys_hdr, 530, 28);
    lv_obj_remove_flag(sys_hdr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* l_sys = lv_label_create(sys_hdr);
    lv_label_set_text(l_sys, "System Instruction (Optional)");
    lv_obj_set_style_text_font(l_sys, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l_sys, lv_color_hex(COL_TEXT_DIM), 0);
    lv_obj_align(l_sys, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* btn_sys_clr = make_btn(sys_hdr, "Clear", 80, 26, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_14);
    lv_obj_align(btn_sys_clr, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(btn_sys_clr, [](lv_event_t*) {
        lv_textarea_set_text(s_set_sysinst_ta, "");
        set_settings_focus(s_set_sysinst_ta);
    }, LV_EVENT_CLICKED, nullptr);

    s_set_sysinst_ta = make_textarea(col_r, "Optional custom instructions (Enter: newline, Ctrl+Enter: save)", 530, 84, false);
    lv_obj_set_style_text_font(s_set_sysinst_ta, &lv_font_montserrat_16, 0);
    lv_textarea_set_max_length(s_set_sysinst_ta, 500);
    lv_obj_add_event_cb(s_set_sysinst_ta, [](lv_event_t*) { set_settings_focus(s_set_sysinst_ta); }, LV_EVENT_CLICKED, nullptr);

    // Gemini 4 Live Voice name input
    lv_obj_t* lv_v = lv_label_create(col_r);
    lv_label_set_text(lv_v, "Gemini 4 Live Voice");
    lv_obj_set_style_text_font(lv_v, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lv_v, lv_color_hex(COL_TEXT_DIM), 0);

    s_set_voice_ta = make_textarea(col_r, "Voice name (e.g. Puck, Cleo, Kore...)", 530, 44, true);
    lv_textarea_set_max_length(s_set_voice_ta, sizeof(s_cfg.voice_name) - 1);
    lv_obj_add_event_cb(s_set_voice_ta, [](lv_event_t*) { set_settings_focus(s_set_voice_ta); }, LV_EVENT_CLICKED, nullptr);

    // Thinking Level selector (1-tap pill row)
    lv_obj_t* lv_t = lv_label_create(col_r);
    lv_label_set_text(lv_t, "Thinking Level");
    lv_obj_set_style_text_font(lv_t, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lv_t, lv_color_hex(COL_TEXT_DIM), 0);

    lv_obj_t* think_row = lv_obj_create(col_r);
    lv_obj_remove_style_all(think_row);
    lv_obj_set_size(think_row, 530, 40);
    lv_obj_set_flex_flow(think_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(think_row, 10, 0);
    lv_obj_remove_flag(think_row, LV_OBJ_FLAG_SCROLLABLE);

    static const char* kThinkDisplay[] = {"Low", "Medium", "High"};
    for (size_t i = 0; i < kThinkCount; ++i) {
        s_set_think_btns[i] = make_btn(think_row, kThinkDisplay[i], 170, 38, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_16);
        lv_obj_add_event_cb(s_set_think_btns[i], [](lv_event_t* e) {
            s_set_think_idx = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
            update_settings_pills();
        }, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
    }

    // Speaker Volume Slider
    lv_obj_t* vol_hdr = lv_obj_create(col_r);
    lv_obj_remove_style_all(vol_hdr);
    lv_obj_set_size(vol_hdr, 530, 22);
    lv_obj_remove_flag(vol_hdr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* lv_vol = lv_label_create(vol_hdr);
    lv_label_set_text(lv_vol, "Speaker Volume");
    lv_obj_set_style_text_font(lv_vol, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lv_vol, lv_color_hex(COL_TEXT_DIM), 0);
    lv_obj_align(lv_vol, LV_ALIGN_LEFT_MID, 0, 0);
    s_set_lbl_vol_val = lv_label_create(vol_hdr);
    lv_label_set_text(s_set_lbl_vol_val, "80%");
    lv_obj_set_style_text_font(s_set_lbl_vol_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_set_lbl_vol_val, lv_color_hex(COL_TEXT), 0);
    lv_obj_align(s_set_lbl_vol_val, LV_ALIGN_RIGHT_MID, 0, 0);

    s_set_sl_vol = lv_slider_create(col_r);
    lv_obj_set_width(s_set_sl_vol, 516);
    lv_slider_set_range(s_set_sl_vol, 0, 100);
    lv_obj_add_event_cb(s_set_sl_vol, [](lv_event_t*) {
        int v = lv_slider_get_value(s_set_sl_vol);
        lv_label_set_text_fmt(s_set_lbl_vol_val, "%d%%", v);
        audio_manager_set_volume(static_cast<uint8_t>(v));
        update_status_bar();
    }, LV_EVENT_VALUE_CHANGED, nullptr);

    // Brightness Slider
    lv_obj_t* br_hdr = lv_obj_create(col_r);
    lv_obj_remove_style_all(br_hdr);
    lv_obj_set_size(br_hdr, 530, 22);
    lv_obj_remove_flag(br_hdr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* lv_br = lv_label_create(br_hdr);
    lv_label_set_text(lv_br, "Display Brightness");
    lv_obj_set_style_text_font(lv_br, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lv_br, lv_color_hex(COL_TEXT_DIM), 0);
    lv_obj_align(lv_br, LV_ALIGN_LEFT_MID, 0, 0);
    s_set_lbl_bright_val = lv_label_create(br_hdr);
    lv_label_set_text(s_set_lbl_bright_val, "85%");
    lv_obj_set_style_text_font(s_set_lbl_bright_val, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_set_lbl_bright_val, lv_color_hex(COL_TEXT), 0);
    lv_obj_align(s_set_lbl_bright_val, LV_ALIGN_RIGHT_MID, 0, 0);

    s_set_sl_bright = lv_slider_create(col_r);
    lv_obj_set_width(s_set_sl_bright, 516);
    lv_slider_set_range(s_set_sl_bright, 15, 100);
    lv_obj_add_event_cb(s_set_sl_bright, [](lv_event_t*) {
        int b = lv_slider_get_value(s_set_sl_bright);
        lv_label_set_text_fmt(s_set_lbl_bright_val, "%d%%", b);
        if (s_board) s_board->set_backlight(static_cast<uint8_t>(b));
    }, LV_EVENT_VALUE_CHANGED, nullptr);

    // Footer Row
    lv_obj_t* ftr = lv_obj_create(card);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_size(ftr, lv_pct(100), 54);
    lv_obj_remove_flag(ftr, LV_OBJ_FLAG_SCROLLABLE);

    s_set_lbl_status = lv_label_create(ftr);
    lv_label_set_text(s_set_lbl_status, "Ready");
    lv_obj_set_style_text_font(s_set_lbl_status, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_set_lbl_status, lv_color_hex(COL_TEXT_DIM), 0);
    lv_obj_align(s_set_lbl_status, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* btn_save = make_btn(ftr, LV_SYMBOL_OK "  Save Settings", 240, 50, COL_GREEN, COL_GREEN, &lv_font_montserrat_20);
    lv_obj_align(btn_save, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(btn_save, [](lv_event_t*) { save_settings_from_modal(true); }, LV_EVENT_CLICKED, nullptr);
}

static void build_power_modals(lv_obj_t* scr)
{
    // 1. Manual Power Off confirmation dialog
    s_modal_power_confirm = lv_obj_create(scr);
    lv_obj_set_size(s_modal_power_confirm, 1280, 720);
    lv_obj_align(s_modal_power_confirm, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_modal_power_confirm, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_modal_power_confirm, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_modal_power_confirm, 0, 0);
    lv_obj_set_style_radius(s_modal_power_confirm, 0, 0);
    lv_obj_add_flag(s_modal_power_confirm, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_modal_power_confirm, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* card = lv_obj_create(s_modal_power_confirm);
    lv_obj_set_size(card, 460, 220);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(COL_RED), 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_style_pad_all(card, 24, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* title = lv_label_create(card);
    lv_label_set_text(title, LV_SYMBOL_POWER "  Power Off M5Tab5?");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);

    lv_obj_t* sub = lv_label_create(card);
    lv_label_set_text(sub, "Enter: Power Off  |  Esc: Cancel");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(COL_TEXT_DIM), 0);

    lv_obj_t* row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 400, 52);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* btn_cancel = make_btn(row, "Cancel", 186, 50, COL_SURFACE_ALT, COL_BORDER, &lv_font_montserrat_18);
    lv_obj_add_event_cb(btn_cancel, [](lv_event_t*) { open_power_confirm(false); }, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* btn_ok = make_btn(row, LV_SYMBOL_POWER " Power Off", 186, 50, COL_RED, COL_RED, &lv_font_montserrat_18);
    lv_obj_add_event_cb(btn_ok, [](lv_event_t*) { trigger_power_off(); }, LV_EVENT_CLICKED, nullptr);

    // 2. 30-second Auto-Shutdown dim & countdown overlay (tap anywhere to stay awake)
    s_modal_auto_off = lv_obj_create(scr);
    lv_obj_set_size(s_modal_auto_off, 1280, 720);
    lv_obj_align(s_modal_auto_off, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_modal_auto_off, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_modal_auto_off, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_modal_auto_off, 0, 0);
    lv_obj_set_style_radius(s_modal_auto_off, 0, 0);
    lv_obj_add_flag(s_modal_auto_off, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_modal_auto_off, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_modal_auto_off, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_modal_auto_off, [](lv_event_t*) {
        mark_user_activity(esp_timer_get_time());
    }, LV_EVENT_PRESSED, nullptr);

    lv_obj_t* acard = lv_obj_create(s_modal_auto_off);
    lv_obj_set_size(acard, 520, 190);
    lv_obj_center(acard);
    lv_obj_set_style_bg_color(acard, lv_color_hex(COL_SURFACE), 0);
    lv_obj_set_style_border_width(acard, 2, 0);
    lv_obj_set_style_border_color(acard, lv_color_hex(COL_AMBER), 0);
    lv_obj_set_style_radius(acard, 20, 0);
    lv_obj_set_style_pad_all(acard, 24, 0);
    lv_obj_set_flex_flow(acard, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(acard, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(acard, 14, 0);
    lv_obj_remove_flag(acard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(acard, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* atitle = lv_label_create(acard);
    lv_label_set_text(atitle, LV_SYMBOL_POWER "  Auto Power Off");
    lv_obj_set_style_text_font(atitle, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(atitle, lv_color_hex(COL_AMBER), 0);

    s_lbl_auto_off_cd = lv_label_create(acard);
    lv_label_set_text(s_lbl_auto_off_cd, "Shutting down in 30s (on battery)");
    lv_obj_set_style_text_font(s_lbl_auto_off_cd, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_lbl_auto_off_cd, lv_color_hex(COL_TEXT), 0);

    lv_obj_t* ahint = lv_label_create(acard);
    lv_label_set_text(ahint, "Tap screen or press any key to stay awake");
    lv_obj_set_style_text_font(ahint, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ahint, lv_color_hex(COL_TEXT_DIM), 0);
}

// ── Public Entry Point ───────────────────────────────────────────────────────
esp_err_t ui_app_start(m5::tab5::m5tab5_component* board, m5::M5Tab5Keyboard* kb)
{
    s_board = board;
    s_kb    = kb;
    s_evt_mutex = xSemaphoreCreateMutex();
    s_last_activity_us = esp_timer_get_time();
    app_config_get(&s_cfg);

    if (s_board) {
        s_board->set_backlight(s_cfg.brightness);
        s_board->ina226_init();
    }

    // Initialize Gemini clients & Wi-Fi
    gemini_text_init(on_text_event, nullptr);
    gemini_live_init(on_live_event, nullptr);

    // Build LVGL UI under lock
    if (!lvgl_port_lock(5000)) {
        ESP_LOGE(TAG, "Failed to lock LVGL");
        return ESP_FAIL;
    }

    init_cjk_fonts();

    lv_obj_t* scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    build_header(scr);
    build_live_view(scr);
    build_text_view(scr);
    build_settings_modal(scr);
    build_power_modals(scr);

    switch_mode(static_cast<app_mode_t>(s_cfg.active_mode));
    update_status_bar();

    lv_timer_create(ui_tick_cb, 33, nullptr);
    lvgl_port_unlock();

    // Hook up keyboard if already detected at boot, and start hotplug monitor
    if (s_kb && s_kb->isInitialized()) {
        s_kb->setKeyCallback(on_keyboard_event, nullptr);
        s_kb->setInterruptConfig(0x07);
        s_kb->setMode(M5_TAB5_KB_MODE_STRING);
        s_kb->setRGBMode(M5_TAB5_KB_RGB_MODE_BINDING);
        s_kb_connected = true;
    }
    xTaskCreatePinnedToCore(kb_hotplug_task, "kb_hotplug", 4096, nullptr, 3, nullptr, 0);

    // Start Wi-Fi STA over ESP-Hosted C6 on a worker task so UI renders immediately
    xTaskCreatePinnedToCore([](void*) {
        esp_err_t werr = wifi_manager_init(on_wifi_state, nullptr);
        if (werr == ESP_OK) {
            auto cfg = std::make_unique<app_config_t>();
            app_config_get(cfg.get());
            if (cfg->wifi_ssid[0] != '\0') {
                wifi_manager_connect(cfg->wifi_ssid, cfg->wifi_pass);
            }
        }
        vTaskDelete(nullptr);
    }, "wifi_init", 6144, nullptr, 5, nullptr, 0);

    // If Wi-Fi or API key is still blank, pop Settings open automatically
    if (s_cfg.wifi_ssid[0] == '\0' || s_cfg.api_key[0] == '\0') {
        if (lvgl_port_lock(1000)) {
            open_settings(true);
            lvgl_port_unlock();
        }
    }

    ESP_LOGI(TAG, "M5Tab5 Gemini UI started");
    return ESP_OK;
}
