// ==============================================
// 8x8 LED Matrix Real-Time Display Header
// ==============================================

#ifndef LED_MATRIX_DISPLAY_H
#define LED_MATRIX_DISPLAY_H

#include <stdint.h>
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
 * @param audio_bytes Total size of the received audio payload in bytes.
 */
void led_matrix_display_stream(const AudioFormatConfig *audio_cfg,
                               const GlobalAudioStats *stats,
                               const AudioFrameResult *results,
                               int num_results,
                               uint64_t audio_bytes);

#endif /* LED_MATRIX_DISPLAY_H */
