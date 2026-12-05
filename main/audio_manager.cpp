#include "audio_manager.h"

#include <string.h>
#include <math.h>
#include <algorithm>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "m5_tab5_component.h"
#include "m5tab5_pinmap.h"

static const char* TAG = "audio_mgr";

// 24 kHz mono ringbuffer in PSRAM: 262144 samples = ~10.9 seconds
static constexpr size_t PLAY_RING_SAMPLES = 262144;
static constexpr size_t PLAY_RING_MASK    = PLAY_RING_SAMPLES - 1;
static constexpr int64_t ECHO_TAIL_US     = 320000;  // 320 ms acoustic tail holdoff

static m5::tab5::m5tab5_component* s_board = nullptr;
static i2s_chan_handle_t s_i2s_tx = nullptr;
static i2s_chan_handle_t s_i2s_rx = nullptr;
static const audio_codec_data_if_t* s_i2s_data_if = nullptr;
static esp_codec_dev_handle_t s_play_dev = nullptr;
static esp_codec_dev_handle_t s_rec_dev  = nullptr;

static int16_t* s_play_ring = nullptr;
static volatile size_t s_ring_wr = 0;
static volatile size_t s_ring_rd = 0;
static volatile uint32_t s_flush_gen = 0;
static portMUX_TYPE s_ring_mux = portMUX_INITIALIZER_UNLOCKED;

static volatile uint8_t s_volume = 80;
static volatile float s_mic_level = 0.0f;
static volatile float s_spk_level = 0.0f;
static volatile int64_t s_last_play_us = 0;
static volatile bool s_playing_active = false;
static bool s_initialized = false;

static int16_t* s_tdm_read_buf = nullptr;
static constexpr size_t TDM_CHUNK_FRAMES_48K = 1440;  // 30 ms @ 48 kHz -> 480 samples @ 16 kHz

static size_t ring_available_read(void)
{
    return (s_ring_wr - s_ring_rd) & PLAY_RING_MASK;
}

static size_t ring_available_write(void)
{
    return (PLAY_RING_SAMPLES - 1) - ring_available_read();
}

uint32_t audio_manager_get_flush_gen(void)
{
    taskENTER_CRITICAL(&s_ring_mux);
    uint32_t gen = s_flush_gen;
    taskEXIT_CRITICAL(&s_ring_mux);
    return gen;
}

static void play_pcm24k_impl(const int16_t* samples, size_t sample_count, bool check_gen, uint32_t expected_gen)
{
    if (!s_initialized || !s_play_ring || !samples || sample_count == 0) return;

    taskENTER_CRITICAL(&s_ring_mux);
    if (check_gen && s_flush_gen != expected_gen) {
        taskEXIT_CRITICAL(&s_ring_mux);
        return;
    }
    size_t avail = ring_available_write();
    if (sample_count > avail) {
        // Drop oldest samples if buffer somehow overflows to stay low-latency
        size_t drop = sample_count - avail;
        s_ring_rd = (s_ring_rd + drop) & PLAY_RING_MASK;
    }
    size_t wr = s_ring_wr;
    size_t first = std::min(sample_count, PLAY_RING_SAMPLES - wr);
    memcpy(s_play_ring + wr, samples, first * sizeof(int16_t));
    if (sample_count > first) {
        memcpy(s_play_ring, samples + first, (sample_count - first) * sizeof(int16_t));
    }
    s_ring_wr = (wr + sample_count) & PLAY_RING_MASK;
    taskEXIT_CRITICAL(&s_ring_mux);
}

void audio_manager_play_pcm24k(const int16_t* samples, size_t sample_count)
{
    play_pcm24k_impl(samples, sample_count, false, 0);
}

void audio_manager_play_pcm24k_guarded(const int16_t* samples, size_t sample_count, uint32_t expected_flush_gen)
{
    play_pcm24k_impl(samples, sample_count, true, expected_flush_gen);
}

void audio_manager_clear_playback(void)
{
    taskENTER_CRITICAL(&s_ring_mux);
    s_ring_rd = s_ring_wr;
    s_flush_gen = s_flush_gen + 1;
    taskEXIT_CRITICAL(&s_ring_mux);
    s_playing_active = false;
    s_spk_level = 0.0f;
}

bool audio_manager_is_playing(void)
{
    if (s_playing_active || ring_available_read() > 0) {
        return true;
    }
    int64_t now = esp_timer_get_time();
    return (now - s_last_play_us) < ECHO_TAIL_US;
}

void audio_manager_play_chime(bool connect_tone)
{
    if (!s_initialized) return;
    // Generate two short smooth sine notes at 24 kHz
    const float f1 = connect_tone ? 523.25f : 587.33f;  // C5 -> G5 or D5 -> A4
    const float f2 = connect_tone ? 783.99f : 440.00f;
    const size_t note_len = 2400;  // 100 ms each
    const size_t total = note_len * 2;
    auto* buf = static_cast<int16_t*>(heap_caps_malloc(total * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) return;

    for (size_t i = 0; i < total; ++i) {
        size_t idx = (i < note_len) ? i : (i - note_len);
        float freq = (i < note_len) ? f1 : f2;
        float t = static_cast<float>(idx) / 24000.0f;
        float env = 1.0f;
        if (idx < 240) env = static_cast<float>(idx) / 240.0f;
        else if (idx > note_len - 480) env = static_cast<float>(note_len - idx) / 480.0f;
        float val = sinf(2.0f * 3.14159265f * freq * t) * env * 7000.0f;
        buf[i] = static_cast<int16_t>(val);
    }
    audio_manager_play_pcm24k(buf, total);
    free(buf);
}

static void audio_play_task(void* arg)
{
    (void)arg;
    // Process 240 samples @ 24 kHz (10 ms) -> 480 stereo frames @ 48 kHz (960 int16s = 1920 bytes)
    constexpr size_t CHUNK_24K = 240;
    constexpr size_t CHUNK_48K_STEREO = CHUNK_24K * 2 * 2;

    auto* in24 = static_cast<int16_t*>(calloc(CHUNK_24K, sizeof(int16_t)));
    auto* out48 = static_cast<int16_t*>(calloc(CHUNK_48K_STEREO, sizeof(int16_t)));
    if (!in24 || !out48) {
        ESP_LOGE(TAG, "Failed to allocate playback task buffers");
        free(in24);
        free(out48);
        vTaskDelete(nullptr);
        return;
    }
    int16_t prev_sample = 0;
    bool was_playing = false;

    ESP_LOGI(TAG, "Audio playback task started");

    while (true) {
        size_t take = 0;
        taskENTER_CRITICAL(&s_ring_mux);
        size_t avail = ring_available_read();
        if (avail > 0) {
            take = std::min(avail, CHUNK_24K);
            size_t rd = s_ring_rd;
            size_t first = std::min(take, PLAY_RING_SAMPLES - rd);
            memcpy(in24, s_play_ring + rd, first * sizeof(int16_t));
            if (take > first) {
                memcpy(in24 + first, s_play_ring, (take - first) * sizeof(int16_t));
            }
            s_ring_rd = (rd + take) & PLAY_RING_MASK;
        }
        taskEXIT_CRITICAL(&s_ring_mux);

        if (take == 0) {
            if (was_playing) {
                // Ramp smoothly down to silence so speaker has zero pop
                for (size_t i = 0; i < CHUNK_24K * 2; ++i) {
                    int16_t s = static_cast<int16_t>((prev_sample * static_cast<int>(CHUNK_24K * 2 - 1 - i)) /
                                                     static_cast<int>(CHUNK_24K * 2));
                    out48[i * 2 + 0] = s;
                    out48[i * 2 + 1] = s;
                }
                esp_codec_dev_write(s_play_dev, out48, CHUNK_48K_STEREO * sizeof(int16_t));
                memset(out48, 0, CHUNK_48K_STEREO * sizeof(int16_t));
                esp_codec_dev_write(s_play_dev, out48, CHUNK_48K_STEREO * sizeof(int16_t));
                prev_sample = 0;
                was_playing = false;
                s_playing_active = false;
                s_last_play_us = esp_timer_get_time();
            }
            s_spk_level *= 0.8f;
            if (s_spk_level < 0.01f) s_spk_level = 0.0f;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (take < CHUNK_24K) {
            memset(in24 + take, 0, (CHUNK_24K - take) * sizeof(int16_t));
        }

        // Upsample 24 kHz mono -> 48 kHz stereo via 1:2 linear interpolation
        double sum_sq = 0.0;
        for (size_t i = 0; i < CHUNK_24K; ++i) {
            int16_t curr = in24[i];
            if (!was_playing && i < 32) {
                // Soft fade-in on burst start
                curr = static_cast<int16_t>((curr * static_cast<int>(i)) / 32);
            }
            int16_t mid = static_cast<int16_t>((static_cast<int32_t>(prev_sample) + static_cast<int32_t>(curr)) >> 1);
            out48[i * 4 + 0] = mid;
            out48[i * 4 + 1] = mid;
            out48[i * 4 + 2] = curr;
            out48[i * 4 + 3] = curr;
            prev_sample = curr;
            sum_sq += static_cast<double>(curr) * static_cast<double>(curr);
        }

        was_playing = true;
        s_playing_active = true;
        s_last_play_us = esp_timer_get_time();

        float rms = sqrtf(static_cast<float>(sum_sq / CHUNK_24K)) / 12000.0f;
        if (rms > 1.0f) rms = 1.0f;
        s_spk_level = s_spk_level * 0.5f + rms * 0.5f;

        esp_codec_dev_write(s_play_dev, out48, CHUNK_48K_STEREO * sizeof(int16_t));
    }
}

esp_err_t audio_manager_init(m5::tab5::m5tab5_component* board, uint8_t initial_volume)
{
    if (s_initialized) return ESP_OK;
    if (!board) return ESP_ERR_INVALID_ARG;
    s_board = board;
    s_volume = std::min<uint8_t>(initial_volume, 100);

    // Enable Tab5 speaker power amp via IO expander 0x43 P1
    esp_err_t err = board->spk_enable(true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "spk_enable failed: %s", esp_err_to_name(err));
    }

    i2c_master_bus_handle_t i2c_bus = board->sys_i2c_master_bus();
    if (!i2c_bus) {
        ESP_LOGE(TAG, "SYS I2C bus unavailable");
        return ESP_ERR_INVALID_STATE;
    }

    // 1. Initialize I2S0 full-duplex @ 48 kHz
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    chan_cfg.dma_desc_num = 8;
    chan_cfg.dma_frame_num = 480;
    err = i2s_new_channel(&chan_cfg, &s_i2s_tx, &s_i2s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_std_gpio_config_t gpio_cfg = {
        .mclk = m5::tab5::M5TAB5_PIN_I2S_MCLK,
        .bclk = m5::tab5::M5TAB5_PIN_I2S_SCLK,
        .ws   = m5::tab5::M5TAB5_PIN_I2S_LCLK,
        .dout = m5::tab5::M5TAB5_PIN_I2S_DOUT,
        .din  = m5::tab5::M5TAB5_PIN_I2S_DSIN,
        .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    };

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = gpio_cfg,
    };
    // Match 64 BCLKs/frame (2x32-bit stereo slots) with RX 4x16-bit TDM slots on shared I2S0 bus
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;

    err = i2s_channel_init_std_mode(s_i2s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s TX init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = i2s_channel_enable(s_i2s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s TX enable failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg = {
            .sample_rate_hz  = 48000,
            .clk_src         = I2S_CLK_SRC_DEFAULT,
            .ext_clk_freq_hz = 0,
            .mclk_multiple   = I2S_MCLK_MULTIPLE_256,
            .bclk_div        = 8,
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode      = I2S_SLOT_MODE_STEREO,
            .slot_mask      = static_cast<i2s_tdm_slot_mask_t>(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
            .ws_width       = I2S_TDM_AUTO_WS_WIDTH,
            .ws_pol         = false,
            .bit_shift      = true,
            .left_align     = false,
            .big_endian     = false,
            .bit_order_lsb  = false,
            .skip_mask      = false,
            .total_slot     = I2S_TDM_AUTO_SLOT_NUM,
        },
        .gpio_cfg = {
            .mclk = m5::tab5::M5TAB5_PIN_I2S_MCLK,
            .bclk = m5::tab5::M5TAB5_PIN_I2S_SCLK,
            .ws   = m5::tab5::M5TAB5_PIN_I2S_LCLK,
            .dout = m5::tab5::M5TAB5_PIN_I2S_DOUT,
            .din  = m5::tab5::M5TAB5_PIN_I2S_DSIN,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
        },
    };

    err = i2s_channel_init_tdm_mode(s_i2s_rx, &tdm_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s RX TDM init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = i2s_channel_enable(s_i2s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s RX enable failed: %s", esp_err_to_name(err));
        return err;
    }

    audio_codec_i2s_cfg_t i2s_data_cfg = {
        .port      = I2S_NUM_0,
        .rx_handle = s_i2s_rx,
        .tx_handle = s_i2s_tx,
        .clk_src   = I2S_CLK_SRC_DEFAULT,
    };
    s_i2s_data_if = audio_codec_new_i2s_data(&i2s_data_cfg);
    if (!s_i2s_data_if) {
        ESP_LOGE(TAG, "audio_codec_new_i2s_data failed");
        return ESP_FAIL;
    }

    // 2. Initialize ES8388 Speaker DAC
    audio_codec_i2c_cfg_t es8388_i2c = {
        .port           = m5::tab5::M5TAB5_I2C_PORT_SYS,
        .addr           = ES8388_CODEC_DEFAULT_ADDR,
        .bus_handle     = i2c_bus,
        .clock_speed_hz = 400000,
    };
    const audio_codec_ctrl_if_t* es8388_ctrl = audio_codec_new_i2c_ctrl(&es8388_i2c);
    if (!es8388_ctrl) {
        ESP_LOGE(TAG, "ES8388 I2C ctrl failed");
        return ESP_FAIL;
    }

    es8388_codec_cfg_t es8388_cfg = {};
    es8388_cfg.ctrl_if     = es8388_ctrl;
    es8388_cfg.codec_mode  = ESP_CODEC_DEV_WORK_MODE_DAC;
    es8388_cfg.master_mode = false;
    es8388_cfg.pa_pin      = -1;

    const audio_codec_if_t* es8388_if = es8388_codec_new(&es8388_cfg);
    if (!es8388_if) {
        ESP_LOGE(TAG, "es8388_codec_new failed");
        return ESP_FAIL;
    }

    esp_codec_dev_cfg_t play_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = es8388_if,
        .data_if  = s_i2s_data_if,
    };
    s_play_dev = esp_codec_dev_new(&play_cfg);
    if (!s_play_dev) {
        ESP_LOGE(TAG, "esp_codec_dev_new(OUT) failed");
        return ESP_FAIL;
    }

    // 3. Initialize ES7210 Quad-Channel Mic ADC
    audio_codec_i2c_cfg_t es7210_i2c = {
        .port           = m5::tab5::M5TAB5_I2C_PORT_SYS,
        .addr           = ES7210_CODEC_DEFAULT_ADDR,
        .bus_handle     = i2c_bus,
        .clock_speed_hz = 400000,
    };
    const audio_codec_ctrl_if_t* es7210_ctrl = audio_codec_new_i2c_ctrl(&es7210_i2c);
    if (!es7210_ctrl) {
        ESP_LOGE(TAG, "ES7210 I2C ctrl failed");
        return ESP_FAIL;
    }

    es7210_codec_cfg_t es7210_cfg = {};
    es7210_cfg.ctrl_if      = es7210_ctrl;
    es7210_cfg.mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4;

    const audio_codec_if_t* es7210_if = es7210_codec_new(&es7210_cfg);
    if (!es7210_if) {
        ESP_LOGE(TAG, "es7210_codec_new failed");
        return ESP_FAIL;
    }

    esp_codec_dev_cfg_t rec_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = es7210_if,
        .data_if  = s_i2s_data_if,
    };
    s_rec_dev = esp_codec_dev_new(&rec_cfg);
    if (!s_rec_dev) {
        ESP_LOGE(TAG, "esp_codec_dev_new(IN) failed");
        return ESP_FAIL;
    }

    // Open both codecs at 48 kHz (open 4-ch TDM RX first so paired 2-ch TX keeps 64 BCLK/frame)
    esp_codec_dev_sample_info_t rec_fs = {
        .bits_per_sample = 16,
        .channel         = 4,
        .channel_mask    = 0,
        .sample_rate     = 48000,
        .mclk_multiple   = 0,
    };
    int codec_ret = esp_codec_dev_open(s_rec_dev, &rec_fs);
    if (codec_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_open(rec) failed: %d", codec_ret);
        return ESP_FAIL;
    }
    esp_codec_dev_set_in_gain(s_rec_dev, 30.0f);

    esp_codec_dev_sample_info_t play_fs = {
        .bits_per_sample = 16,
        .channel         = 2,
        .channel_mask    = 0,
        .sample_rate     = 48000,
        .mclk_multiple   = 0,
    };
    codec_ret = esp_codec_dev_open(s_play_dev, &play_fs);
    if (codec_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_open(play) failed: %d", codec_ret);
        return ESP_FAIL;
    }

    // Allocate PSRAM playback ringbuffer & TDM scratch buffer
    s_play_ring = static_cast<int16_t*>(
        heap_caps_calloc(PLAY_RING_SAMPLES, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_tdm_read_buf = static_cast<int16_t*>(
        heap_caps_calloc(TDM_CHUNK_FRAMES_48K * 4, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_play_ring || !s_tdm_read_buf) {
        ESP_LOGE(TAG, "Failed to allocate audio buffers");
        return ESP_ERR_NO_MEM;
    }

    s_initialized = true;
    audio_manager_set_volume(s_volume);

    if (xTaskCreatePinnedToCore(audio_play_task, "audio_play", 4096, nullptr, 7, nullptr, 1) != pdPASS) {
        ESP_LOGE(TAG, "Failed to start audio_play task");
        s_initialized = false;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Audio manager initialized (ES8388 + ES7210 @ 48 kHz duplex)");
    return ESP_OK;
}

void audio_manager_set_volume(uint8_t volume)
{
    if (volume > 100) volume = 100;
    s_volume = volume;
    if (!s_initialized || !s_play_dev) return;

    if (volume == 0) {
        esp_codec_dev_set_out_mute(s_play_dev, true);
    } else {
        esp_codec_dev_set_out_mute(s_play_dev, false);
        esp_codec_dev_set_out_vol(s_play_dev, volume);
    }
}

uint8_t audio_manager_get_volume(void)
{
    return s_volume;
}

bool audio_manager_headphones_connected(void)
{
    static int64_t s_last_hp_poll_us = 0;
    static bool s_hp_cached = false;
    int64_t now = esp_timer_get_time();
    if (s_board && (now - s_last_hp_poll_us) >= 500000) {
        s_last_hp_poll_us = now;
        s_hp_cached = s_board->headphone_detected();
    }
    return s_hp_cached;
}

size_t audio_manager_read_pcm16k(int16_t* out_samples, size_t sample_count)
{
    if (!s_initialized || !s_rec_dev || !out_samples || sample_count == 0) {
        return 0;
    }

    bool use_hp_mic = audio_manager_headphones_connected();
    size_t written = 0;
    double sum_sq = 0.0;

    while (written < sample_count) {
        size_t need_16k = sample_count - written;
        size_t max_16k  = TDM_CHUNK_FRAMES_48K / 3;
        size_t chunk_16k = std::min(need_16k, max_16k);
        size_t frames_48k = chunk_16k * 3;
        size_t read_bytes = frames_48k * 4 * sizeof(int16_t);

        esp_err_t err = esp_codec_dev_read(s_rec_dev, s_tdm_read_buf, read_bytes);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_codec_dev_read failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(10));
            break;
        }

        // ES7210 channel layout on Tab5: [0: MIC-L, 1: AEC-REF, 2: MIC-R, 3: MIC-HP]
        // Decimate 48 kHz -> 16 kHz (3-sample boxcar average)
        for (size_t i = 0; i < chunk_16k; ++i) {
            int32_t acc = 0;
            for (size_t k = 0; k < 3; ++k) {
                const int16_t* frame = s_tdm_read_buf + ((i * 3 + k) * 4);
                if (use_hp_mic) {
                    acc += frame[3];
                } else {
                    acc += (static_cast<int32_t>(frame[0]) + static_cast<int32_t>(frame[2])) >> 1;
                }
            }
            int32_t val = acc / 3;
            // Gentle +6dB digital boost for comfortable speaking distance
            val = val * 2;
            if (val > 32767) val = 32767;
            if (val < -32768) val = -32768;
            int16_t s = static_cast<int16_t>(val);
            out_samples[written++] = s;
            sum_sq += static_cast<double>(s) * static_cast<double>(s);
        }
    }

    if (written > 0) {
        float rms = sqrtf(static_cast<float>(sum_sq / written)) / 9000.0f;
        if (rms > 1.0f) rms = 1.0f;
        s_mic_level = s_mic_level * 0.45f + rms * 0.55f;
    }
    return written;
}

float audio_manager_get_mic_level(void)
{
    return s_mic_level;
}

float audio_manager_get_spk_level(void)
{
    return s_spk_level;
}
