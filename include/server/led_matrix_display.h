// ==============================================
// 8x8 LED Matrix Real-Time Display Header
// ==============================================

#ifndef LED_MATRIX_DISPLAY_H
#define LED_MATRIX_DISPLAY_H

#include <stdint.h>
#include <time.h>
#include "audio_config.h"
#include "audio_processor.h"
#include "audio_classifier.h"

/**
 * @brief Plays the per-window LED heights on the 8x8 matrix in real time:
 *        one frame per FFT window, spaced by the window hop
 *        (hop_size / sample_rate), so the bars follow the audio.
 *
 * The BPM-derived refresh interval and decay only shape how the bars fall
 * between frames (firmware-side animation).
 *
 * @param audio_cfg Pointer to the audio format configuration.
 * @param stats     Pointer to consolidated global audio classification and timing stats.
 * @param frames     Heights of every window of the whole audio, in time order.
 * @param start_time Optional shared CLOCK_MONOTONIC start time.
 */
void led_matrix_display_stream(const AudioFormatConfig *audio_cfg,
                               const GlobalAudioStats *stats,
                               const AudioWindowFrames *frames,
                               const struct timespec *start_time);

#endif /* LED_MATRIX_DISPLAY_H */
