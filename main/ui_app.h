#pragma once

#include "esp_err.h"

namespace m5 {
class M5Tab5Keyboard;
namespace tab5 {
class m5tab5_component;
}
}

esp_err_t ui_app_start(m5::tab5::m5tab5_component* board, m5::M5Tab5Keyboard* kb);
