// ==============================================
// Audio Chunk & FFT Spectral Processor Header
// ==============================================

#ifndef AUDIO_PROCESSOR_H
#define AUDIO_PROCESSOR_H

#include <stddef.h>
#include <stdint.h>
#include "audio_config.h"

/**
 * @brief Summary output produced after analyzing a PCM audio chunk.
 */
typedef struct
{
    double band_rms[AUDIO_NUM_BANDS]; /**< Raw RMS amplitude per band for classification/heuristics. */
    float bpm;                        /**< Estimated tempo in beats per minute (BPM). */
    double overall_rms;               /**< Global RMS energy across the analyzed audio. */
    double spectral_centroid_hz;      /**< Weighted average frequency (Hz) indicating brightness. */
    double low_to_high_ratio;         /**< Ratio of low-band energy to high-band energy. */
    size_t frames_processed;          /**< Total sliding windows analyzed in this chunk. */
} AudioFrameResult;

/**
 * @brief LED heights for every sliding FFT window of a chunk, in time order.
 *
 * heights[w * AUDIO_NUM_BANDS + b] is the height [0..AUDIO_LED_MAX_HEIGHT]
 * of band b in window w. The caller frees heights with free().
 */
typedef struct
{
    uint8_t *heights;   /**< num_windows * AUDIO_NUM_BANDS heights, or NULL. */
    size_t num_windows; /**< Number of analyzed windows. */
} AudioWindowFrames;

/**
 * @brief Samples between the starts of two consecutive FFT windows
 *        (fft_window_size * (1 - overlap_ratio), at least 1).
 *
 * @param config Loaded and validated audio configuration.
 * @return size_t Hop size in samples.
 */
size_t audio_hop_size(const AudioFormatConfig *config);

/**
 * @brief Orchestrates windowing, FFTW3 spectral analysis, 8-band RMS LED mapping,
 *        and tempo (BPM) estimation using parameters from audio.config.
 *
 * @param pcm_buffer Pointer to decrypted PCM audio samples.
 * @param num_bytes Size of pcm_buffer in bytes.
 * @param config Loaded and validated audio configuration.
 * @param out_results Optional pointer to receive the analysis summary (may be NULL).
 * @param out_frames Optional pointer (may be NULL) receiving the LED heights of every window.
 * @return int 0 on success, or -1 on error.
 */
int process_audio_chunk(const uint8_t *pcm_buffer, size_t num_bytes,
                        const AudioFormatConfig *config,
                        AudioFrameResult *out_results,
                        AudioWindowFrames *out_frames);

#endif /* AUDIO_PROCESSOR_H */
