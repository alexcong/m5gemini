#include "lcd_init.h"

#include "m5_tab5_component.h"
#include "lvgl_port.h"
#include "lvgl_port_disp.h"
#include "lvgl_port_touch.h"
#include "esp_log.h"

static const char* TAG = "lcd_init";
static lv_display_t* s_disp = nullptr;
static lv_indev_t* s_touch  = nullptr;

static constexpr uint32_t LCD_H_RES = 720;
static constexpr uint32_t LCD_V_RES = 1280;

esp_err_t app_lcd_lvgl_init(m5::tab5::m5tab5_component& board)
{
    if (s_disp != nullptr) return ESP_OK;

    esp_lcd_panel_handle_t panel = board.lcd_panel();
    if (!panel) {
        ESP_LOGE(TAG, "LCD panel handle unavailable");
        return ESP_ERR_INVALID_STATE;
    }

    lvgl_port_cfg_t lvgl_cfg   = {};
    lvgl_cfg.task_priority     = 6;
    lvgl_cfg.task_stack        = 32768;
    lvgl_cfg.task_affinity     = 1;
    lvgl_cfg.task_max_sleep_ms = 500;
    lvgl_cfg.timer_period_ms   = 5;
    esp_err_t ret              = lvgl_port_init(&lvgl_cfg);
    if (ret != ESP_OK) return ret;

    lvgl_disp_cfg_t disp_cfg    = {};
    disp_cfg.panel_handle       = panel;
    disp_cfg.hres               = LCD_H_RES;
    disp_cfg.vres               = LCD_V_RES;
    disp_cfg.buffer_size        = LCD_H_RES * LCD_V_RES;
    disp_cfg.color_format       = LV_COLOR_FORMAT_RGB565;
    disp_cfg.flags.full_refresh = 0;
    disp_cfg.flags.direct_mode  = 1;
    disp_cfg.flags.buff_spiram  = 1;
    disp_cfg.flags.sw_rotate    = 1;

    lvgl_disp_dsi_cfg_t dsi_cfg = {};
    dsi_cfg.sw_rotation         = LV_DISPLAY_ROTATION_90;  // 1280x720 Landscape
    dsi_cfg.flags.avoid_tearing = 1;
    dsi_cfg.flags.use_ppa       = 1;

    s_disp = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
    if (!s_disp) {
        ESP_LOGE(TAG, "lvgl_port_add_disp_dsi failed");
        return ESP_FAIL;
    }

    esp_lcd_touch_handle_t touch = board.touch_panel();
    if (touch) {
        lvgl_touch_cfg_t touch_cfg = {};
        touch_cfg.disp             = s_disp;
        touch_cfg.handle           = touch;
        s_touch                    = lvgl_port_add_touch(&touch_cfg);
        if (s_touch) {
            lvgl_port_set_touch_rotation(s_touch, LV_DISPLAY_ROTATION_90);
        }
    }

    ESP_LOGI(TAG, "LVGL initialized (1280x720 landscape with PPA)");
    return ESP_OK;
}
