#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

namespace m5::tab5 {
class m5tab5_component;
}

esp_err_t audio_manager_init(m5::tab5::m5tab5_component* board, uint8_t initial_volume);
void audio_manager_set_volume(uint8_t volume);
uint8_t audio_manager_get_volume(void);

// Queue 24 kHz 16-bit signed mono PCM samples (from Gemini Live API) for speaker playback
void audio_manager_play_pcm24k(const int16_t* samples, size_t sample_count);

// Guarded version: drops chunk atomically if audio_manager_clear_playback() ran since expected_flush_gen
uint32_t audio_manager_get_flush_gen(void);
void audio_manager_play_pcm24k_guarded(const int16_t* samples, size_t sample_count, uint32_t expected_flush_gen);

// Immediately stop & clear any queued playback audio (for barge-in / interrupt)
void audio_manager_clear_playback(void);

// True while speaker is outputting audio (including a brief acoustic echo tail window)
bool audio_manager_is_playing(void);

// Play a pleasant connect/disconnect chime
void audio_manager_play_chime(bool connect_tone);

// Read 16 kHz 16-bit signed mono PCM samples from Tab5 mics (blocks until sample_count filled)
// Returns number of 16 kHz samples read.
size_t audio_manager_read_pcm16k(int16_t* out_samples, size_t sample_count);

// Audio levels (0.0 .. 1.0) for UI visualizer
float audio_manager_get_mic_level(void);
float audio_manager_get_spk_level(void);
bool audio_manager_headphones_connected(void);
