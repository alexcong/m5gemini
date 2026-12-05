#pragma once

#include "esp_err.h"

namespace m5::tab5 {
class m5tab5_component;
}

esp_err_t app_lcd_lvgl_init(m5::tab5::m5tab5_component& board);
