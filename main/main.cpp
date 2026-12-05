#include <stdio.h>
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "m5_tab5_component.h"
#include "m5_tab5_keyboard.h"
#include "app_config.h"
#include "lcd_init.h"
#include "audio_manager.h"
#include "ui_app.h"

static const char* TAG = "m5gemini";

static m5::tab5::m5tab5_component s_board;
static m5::M5Tab5Keyboard s_keyboard;

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "=== M5Stack Tab5 Gemini 4 Client Booting ===");

    // 1. Load NVS config
    ESP_ERROR_CHECK(app_config_init());
    app_config_t cfg;
    app_config_get(&cfg);

    // 2. Initialize Tab5 Board (IO expanders, auto-detect LCD/Touch, SYS I2C)
    m5::tab5::m5tab5_component_config_t board_cfg = {};
    esp_err_t ret = s_board.begin(board_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Tab5 board init failed: %s", esp_err_to_name(ret));
        return;
    }
    if (const auto* var = s_board.variant()) {
        ESP_LOGI(TAG, "Detected Tab5 display variant: %s", var->id);
    }

    // 3. Power ON ESP32-C6 Wi-Fi coprocessor (internal antenna) and allow C6 SDIO slave to boot
    s_board.set_rf_antenna(m5::tab5::M5TAB5_RF_ANTENNA_INTERNAL);
    ret = s_board.wlan_power(true);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wlan_power(true) failed: %s", esp_err_to_name(ret));
    }
    vTaskDelay(pdMS_TO_TICKS(300));

    // 4. Initialize LVGL 9 (1280x720 landscape + PPA + Touch)
    ESP_ERROR_CHECK(app_lcd_lvgl_init(s_board));

    // 5. Initialize Full-Duplex Audio (ES8388 Speaker + ES7210 Dual Mic + SPK_EN)
    ret = audio_manager_init(&s_board, cfg.volume);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Audio init failed: %s (text chat will still work)", esp_err_to_name(ret));
    }

    // 6. Initialize M5Tab5 Physical Keyboard on Ext.Port1 I2C (0x6D, SDA=0, SCL=1, INT=50)
    m5::M5Tab5Keyboard::setLogLevel(M5_TAB5_KB_LOG_LEVEL_WARN);
    m5_tab5_kb_err_t kb_err = s_keyboard.begin(
        I2C_NUM_1, M5_TAB5_KB_DEFAULT_ADDR, M5_TAB5_KB_DEFAULT_SDA, M5_TAB5_KB_DEFAULT_SCL,
        M5_TAB5_KB_I2C_FREQ_400K, M5_TAB5_KB_DEFAULT_INT, M5_TAB5_KB_INT_MODE_HARDWARE);
    if (kb_err == M5_TAB5_KB_OK) {
        uint8_t ver = 0;
        s_keyboard.getVersion(&ver);
        ESP_LOGI(TAG, "Tab5 Keyboard detected at boot (FW 0x%02X)", ver);
    } else {
        ESP_LOGW(TAG, "Tab5 Keyboard not found at boot; hotplug task will watch for it");
    }

    // 7. Launch UI + Wi-Fi + Gemini clients
    ESP_ERROR_CHECK(ui_app_start(&s_board, &s_keyboard));

    ESP_LOGI(TAG, "Boot complete!");
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
