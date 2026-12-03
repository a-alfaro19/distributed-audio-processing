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
 * @brief Streams a consolidated audio analysis frames to the 8x8 LED matrix
 *        in real time according to sample rate, BPM, and timing parameters.
 *
 *
 * @param audio_cfg   Pointer to the audio format configuration.
 * @param stats       Pointer to consolidated global audio classification and timing stats.
 * @param results     Array of audio analysis results.
 * @param num_results Number of entries in the @p results array.
 * @param pcm_bytes   Size of the WAV PCM data chunk in bytes.
 * @param sample_rate Sample rate parsed from the reconstructed WAV.
 * @param block_align Bytes per complete PCM sample frame.
 * @param start_time  Optional shared CLOCK_MONOTONIC start time.
 */
void led_matrix_display_stream(const AudioFormatConfig *audio_cfg,
                               const GlobalAudioStats *stats,
                               const AudioFrameResult *results,
                               int num_results,
                               uint64_t pcm_bytes,
                               uint32_t sample_rate,
                               uint16_t block_align,
                               const struct timespec *start_time);

#endif /* LED_MATRIX_DISPLAY_H */
