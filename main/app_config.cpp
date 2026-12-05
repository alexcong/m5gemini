#include "app_config.h"

#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char* TAG = "app_config";
static const char* NVS_NS = "m5gemini";

static app_config_t s_cfg;
static SemaphoreHandle_t s_mutex = nullptr;

static void set_defaults(app_config_t* cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    strncpy(cfg->voice_name, "Puck", sizeof(cfg->voice_name) - 1);
    strncpy(cfg->thinking_level, "medium", sizeof(cfg->thinking_level) - 1);
    cfg->volume             = 80;
    cfg->brightness         = 85;
    cfg->echo_mode          = AUDIO_ECHO_AUTO_GATE;
    cfg->active_mode        = APP_MODE_LIVE;
    cfg->tool_google_search = true;
    cfg->tool_url_context   = true;
    cfg->tool_code_exec     = true;
}

static void load_str(nvs_handle_t h, const char* key, char* dst, size_t dst_size)
{
    size_t len = dst_size;
    (void)nvs_get_str(h, key, dst, &len);
}

esp_err_t app_config_init(void)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS due to %s", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    set_defaults(&s_cfg);

    nvs_handle_t h = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        load_str(h, "wifi_ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
        load_str(h, "wifi_pass", s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass));
        load_str(h, "api_key", s_cfg.api_key, sizeof(s_cfg.api_key));
        load_str(h, "voice_name", s_cfg.voice_name, sizeof(s_cfg.voice_name));
        if (s_cfg.voice_name[0] == '\0') {
            strncpy(s_cfg.voice_name, "Puck", sizeof(s_cfg.voice_name) - 1);
        }
        load_str(h, "think_lvl", s_cfg.thinking_level, sizeof(s_cfg.thinking_level));
        load_str(h, "sys_inst", s_cfg.system_instruction, sizeof(s_cfg.system_instruction));

        uint8_t u8 = 0;
        if (nvs_get_u8(h, "volume", &u8) == ESP_OK && u8 <= 100) s_cfg.volume = u8;
        if (nvs_get_u8(h, "brightness", &u8) == ESP_OK && u8 >= 15 && u8 <= 100) s_cfg.brightness = u8;
        if (nvs_get_u8(h, "echo_mode", &u8) == ESP_OK && u8 <= AUDIO_ECHO_OPEN_MIC) s_cfg.echo_mode = u8;
        if (nvs_get_u8(h, "active_mode", &u8) == ESP_OK && u8 <= APP_MODE_NEON) s_cfg.active_mode = u8;
        if (nvs_get_u8(h, "t_search", &u8) == ESP_OK) s_cfg.tool_google_search = (u8 != 0);
        if (nvs_get_u8(h, "t_url", &u8) == ESP_OK) s_cfg.tool_url_context = (u8 != 0);
        if (nvs_get_u8(h, "t_code", &u8) == ESP_OK) s_cfg.tool_code_exec = (u8 != 0);
        nvs_close(h);
    }

    ESP_LOGI(TAG, "Loaded config: ssid='%s', api_key=%s, voice='%s', think='%s', tools=[S:%d U:%d C:%d], sys_inst=%s",
             s_cfg.wifi_ssid, s_cfg.api_key[0] ? "(set)" : "(empty)", s_cfg.voice_name,
             s_cfg.thinking_level, s_cfg.tool_google_search, s_cfg.tool_url_context, s_cfg.tool_code_exec,
             s_cfg.system_instruction[0] ? "(custom)" : "(none)");
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void app_config_get(app_config_t* out)
{
    if (!out) return;
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_cfg;
    if (s_mutex) xSemaphoreGive(s_mutex);
}

esp_err_t app_config_save(const app_config_t* cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);

    app_config_t next = *cfg;
    if (next.voice_name[0] == '\0') {
        strncpy(next.voice_name, "Puck", sizeof(next.voice_name) - 1);
        next.voice_name[sizeof(next.voice_name) - 1] = '\0';
    }
    if (next.volume > 100) next.volume = 100;
    if (next.brightness < 15) next.brightness = 15;
    if (next.brightness > 100) next.brightness = 100;

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        if (err == ESP_OK) err = nvs_set_str(h, "wifi_ssid", next.wifi_ssid);
        if (err == ESP_OK) err = nvs_set_str(h, "wifi_pass", next.wifi_pass);
        if (err == ESP_OK) err = nvs_set_str(h, "api_key", next.api_key);
        if (err == ESP_OK) err = nvs_set_str(h, "voice_name", next.voice_name);
        if (err == ESP_OK) err = nvs_set_str(h, "think_lvl", next.thinking_level);
        if (err == ESP_OK) err = nvs_set_str(h, "sys_inst", next.system_instruction);
        if (err == ESP_OK) err = nvs_set_u8(h, "volume", next.volume);
        if (err == ESP_OK) err = nvs_set_u8(h, "brightness", next.brightness);
        if (err == ESP_OK) err = nvs_set_u8(h, "echo_mode", next.echo_mode);
        if (err == ESP_OK) err = nvs_set_u8(h, "active_mode", next.active_mode);
        if (err == ESP_OK) err = nvs_set_u8(h, "t_search", next.tool_google_search ? 1 : 0);
        if (err == ESP_OK) err = nvs_set_u8(h, "t_url", next.tool_url_context ? 1 : 0);
        if (err == ESP_OK) err = nvs_set_u8(h, "t_code", next.tool_code_exec ? 1 : 0);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }

    if (err == ESP_OK) {
        s_cfg = next;
    }

    if (s_mutex) xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "Saved config to NVS: %s", esp_err_to_name(err));
    return err;
}
