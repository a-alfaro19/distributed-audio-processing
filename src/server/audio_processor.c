// ======================================================
// FFTW3 Audio Spectral & Tempo Processor Implementation
// ======================================================

#include <stdlib.h>
#include <math.h>
#include <fftw3.h>
#include <common/logger.h>
#include "audio_processor.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/**
 * @brief Maintains temporal state across sliding audio windows for beat onset
 *        detection and real-time tempo (BPM) estimation.
 */
typedef struct
{
    double prev_rms[AUDIO_NUM_BANDS]; /**< Previous frame RMS amplitude per frequency band. */
    int has_prev_frame;               /**< Non-zero once at least one frame has been processed. */
    double *onset_times_sec;          /**< Ring/history buffer of detected beat onset timestamps (s). */
    size_t onset_count;               /**< Current number of stored onset timestamps. */
    size_t onset_capacity;            /**< Allocated capacity of onset_times_sec. */
    double last_onset_time_sec;       /**< Timestamp (s) of the most recent accepted beat onset. */
    float current_bpm;                /**< Smoothed tempo estimate in beats per minute (BPM). */
} TempoTracker;

/**
 * @brief Allocates FFTW3 aligned memory and creates the Real-to-Complex (r2c) execution plan.
 *
 * @param window_size Size of the FFT window.
 * @param out_in Pointer to store the allocated input buffer.
 * @param out_out Pointer to store the allocated output complex buffer.
 * @param out_plan Pointer to store the created FFTW plan.
 * @return int 0 on success, or -1 on failure.
 */
static int init_fft_resources(size_t window_size, double **out_in, fftw_complex **out_out, fftw_plan *out_plan)
{
    // 1. Allocate SIMD-aligned memory buffers for FFTW input and output
    double *in = (double *)fftw_malloc(sizeof(double) * window_size);
    fftw_complex *out = (fftw_complex *)fftw_malloc(sizeof(fftw_complex) * (window_size / 2 + 1));

    if (!in || !out)
    {
        log_msg(LOG_LEVEL_ERROR, "AudioProcessor", "Failed to allocate SIMD-aligned FFTW buffers");
        if (in)
            fftw_free(in);
        if (out)
            fftw_free(out);
        return -1;
    }

    // 2. Create the Real-to-Complex (r2c) FFT plan using FFTW_ESTIMATE for rapid initialization
    fftw_plan plan = fftw_plan_dft_r2c_1d((int)window_size, in, out, FFTW_ESTIMATE);
    if (!plan)
    {
        log_msg(LOG_LEVEL_ERROR, "AudioProcessor", "Failed to create FFTW r2c plan");
        fftw_free(in);
        fftw_free(out);
        return -1;
    }

    *out_in = in;
    *out_out = out;
    *out_plan = plan;
    return 0;
}

/**
 * @brief Releases FFTW execution plan and aligned input/output buffers safely.
 *
 * @param in Pointer to the real input buffer allocated with fftw_malloc (may be NULL).
 * @param out Pointer to the complex output buffer allocated with fftw_malloc (may be NULL).
 * @param plan FFTW execution plan to destroy (may be NULL).
 */
static void free_fft_resources(double *in, fftw_complex *out, fftw_plan plan)
{
    // 1. Destroy the FFTW plan if it was created
    if (plan)
    {
        fftw_destroy_plan(plan);
    }

    // 2. Release aligned input and output buffers if allocated
    if (in)
    {
        fftw_free(in);
    }
    if (out)
    {
        fftw_free(out);
    }
}

/**
 * @brief Initializes a TempoTracker instance and allocates its onset timestamp buffer.
 *
 * @param tracker Pointer to the TempoTracker structure to initialize.
 * @param capacity Maximum number of beat onset timestamps to store.
 * @return int 0 on success, or -1 on invalid arguments or allocation failure.
 */
static int init_tempo_tracker(TempoTracker *tracker, size_t capacity, float initial_bpm)
{
    // 1. Validate inputs
    if (!tracker || capacity < 2 || initial_bpm <= 0.0f)
    {
        return -1;
    }

    // 2. Allocate memory for the onset timestamp history
    tracker->onset_times_sec = (double *)malloc(sizeof(double) * capacity);
    if (!tracker->onset_times_sec)
    {
        log_msg(LOG_LEVEL_ERROR, "AudioProcessor", "Failed to allocate BPM onset buffer");
        return -1;
    }

    // 3. Zero-initialize previous band RMS values
    for (int i = 0; i < AUDIO_NUM_BANDS; i++)
    {
        tracker->prev_rms[i] = 0.0;
    }

    // 4. Initialize tracking state and default tempo
    tracker->has_prev_frame = 0;
    tracker->onset_count = 0;
    tracker->onset_capacity = capacity;
    tracker->last_onset_time_sec = -10.0;
    tracker->current_bpm = initial_bpm;
    return 0;
}

/**
 * @brief Releases resources allocated by a TempoTracker instance and resets its state fields.
 *
 * @param tracker Pointer to the TempoTracker structure to clean up.
 */
static void free_tempo_tracker(TempoTracker *tracker)
{
    // 1. Safely handle a NULL pointer
    if (!tracker)
    {
        return;
    }

    // 2. Free the onset history buffer and clear the pointer to avoid dangling references
    free(tracker->onset_times_sec);
    tracker->onset_times_sec = NULL;

    // 3. Reset capacity and counter state
    tracker->onset_count = 0;
    tracker->onset_capacity = 0;
    tracker->has_prev_frame = 0;
}

/**
 * @brief Allocates and pre-computes the Hann window coefficients to minimize spectral leakage.
 *
 * @param window_size Size of the FFT window.
 * @return double* Dynamically allocated array of Hann window coefficients, or NULL on failure.
 */
static double *create_hann_window(size_t window_size)
{
    // 1. Allocate memory for the Hann window coefficient buffer
    double *hann_window = (double *)malloc(sizeof(double) * window_size);
    if (!hann_window)
    {
        log_msg(LOG_LEVEL_ERROR, "AudioProcessor", "Failed to allocate Hann window buffer");
        return NULL;
    }

    // 2. Compute the Hann window weighting coefficients to minimize spectral leakage
    for (size_t i = 0; i < window_size; i++)
    {
        hann_window[i] = 0.5 * (1.0 - cos((2.0 * M_PI * i) / (window_size - 1)));
    }

    return hann_window;
}

/**
 * @brief Computes per-band RMS amplitudes from an FFT spectrum and maps them
 *        to normalized LED bar heights in the range [0, AUDIO_LED_MAX_HEIGHT] using config settings.
 *
 * @param fft_out Complex frequency bins produced by an FFTW real-to-complex transform.
 * @param num_bins Total number of bins in fft_out (window_size / 2 + 1).
 * @param window_size FFT window length in samples used for frequency and amplitude scaling.
 * @param config Validated audio configuration containing band edges and RMS ceiling.
 * @param out_rms Output array receiving the RMS amplitude for each frequency band.
 * @param out_leds Output array receiving the clamped LED height [0..AUDIO_LED_MAX_HEIGHT] per band.
 * @param out_centroid_hz Output pointer receiving the frame spectral centroid in Hz.
 */
static void compute_band_rms_and_leds(const fftw_complex *fft_out, size_t num_bins,
                                      size_t window_size, const AudioFormatConfig *config,
                                      double out_rms[AUDIO_NUM_BANDS],
                                      int out_leds[AUDIO_NUM_BANDS],
                                      double *out_centroid_hz)
{
    // 1. Initialize per-band squared-magnitude accumulators, bin counters, and amplitude scale
    double energy_sum[AUDIO_NUM_BANDS] = {0.0};
    size_t bin_counts[AUDIO_NUM_BANDS] = {0};
    const double norm_factor = 2.0 / (double)window_size;
    const double *edges = config->band_edges_hz;

    double weighted_freq_sum = 0.0;
    double magnitude_sum = 0.0;

    // 2. Accumulate squared bin magnitudes into their corresponding frequency bands (skipping DC at k = 0)
    for (size_t k = 1; k < num_bins; k++)
    {
        double freq_hz = ((double)k * config->sample_rate) / (double)window_size;
        double re = fft_out[k][0] * norm_factor;
        double im = fft_out[k][1] * norm_factor;
        double mag = sqrt((re * re) + (im * im));
        double mag_sq = mag * mag;

        weighted_freq_sum += freq_hz * mag;
        magnitude_sum += mag;

        if (freq_hz < edges[0] || freq_hz >= edges[AUDIO_NUM_BANDS])
        {
            continue;
        }

        for (int b = 0; b < AUDIO_NUM_BANDS; b++)
        {
            if (freq_hz >= edges[b] && freq_hz < edges[b + 1])
            {
                energy_sum[b] += mag_sq;
                bin_counts[b]++;
                break;
            }
        }
    }

    // 3. Calculate band RMS, store raw band levels, and map to rounded [0..AUDIO_LED_MAX_HEIGHT] LED heights
    for (int b = 0; b < AUDIO_NUM_BANDS; b++)
    {
        double rms = (bin_counts[b] > 0)
                         ? sqrt(energy_sum[b] / (double)bin_counts[b])
                         : 0.0;
        out_rms[b] = rms;

        double scaled = (rms / config->band_rms_ceiling) * AUDIO_LED_MAX_HEIGHT;
        if (scaled < 0.0)
            scaled = 0.0;
        if (scaled > AUDIO_LED_MAX_HEIGHT)
            scaled = AUDIO_LED_MAX_HEIGHT;
        out_leds[b] = (int)llround(scaled);
    }

    // 4. Compute spectral centroid in Hz for this frame
    if (out_centroid_hz)
    {
        *out_centroid_hz = (magnitude_sum > 1e-12)
                               ? (weighted_freq_sum / magnitude_sum)
                               : 0.0;
    }
}

/**
 * @brief Updates beat onset history from low-band spectral flux and estimates tempo in BPM
 *        using threshold parameters from config.
 *
 * @param tracker Pointer to the initialized TempoTracker state.
 * @param current_rms Current frame RMS amplitude per frequency band.
 * @param frame_time_sec Timestamp of the current audio window in seconds.
 * @param config Validated audio configuration containing onset and beat interval settings.
 * @return float Smoothed tempo estimate in beats per minute (BPM).
 */
static float estimate_bpm(TempoTracker *tracker, const double current_rms[AUDIO_NUM_BANDS],
                          double frame_time_sec, const AudioFormatConfig *config)
{
    // 1. Compute positive spectral flux across Sub-bass (0) and Mid-bass (1) bands
    double flux = 0.0;
    if (tracker->has_prev_frame)
    {
        for (int b = 0; b <= 1; b++)
        {
            double diff = current_rms[b] - tracker->prev_rms[b];
            if (diff > 0.0)
            {
                flux += diff;
            }
        }
    }

    // 2. Save current RMS frame as the reference for the next window
    for (int b = 0; b < AUDIO_NUM_BANDS; b++)
    {
        tracker->prev_rms[b] = current_rms[b];
    }
    tracker->has_prev_frame = 1;

    // 3. Register a new beat onset if flux exceeds threshold and refractory period has passed
    if (flux > config->onset_flux_threshold &&
        (frame_time_sec - tracker->last_onset_time_sec) >= config->min_beat_interval_sec)
    {
        tracker->last_onset_time_sec = frame_time_sec;

        if (tracker->onset_count < tracker->onset_capacity)
        {
            tracker->onset_times_sec[tracker->onset_count++] = frame_time_sec;
        }
        else
        {
            for (size_t i = 1; i < tracker->onset_capacity; i++)
            {
                tracker->onset_times_sec[i - 1] = tracker->onset_times_sec[i];
            }
            tracker->onset_times_sec[tracker->onset_capacity - 1] = frame_time_sec;
        }
    }

    // 4. Average valid inter-onset intervals (50-200 BPM) and smooth the BPM estimate
    if (tracker->onset_count >= 2)
    {
        double dt_sum = 0.0;
        size_t valid_intervals = 0;

        for (size_t i = 1; i < tracker->onset_count; i++)
        {
            double dt = tracker->onset_times_sec[i] - tracker->onset_times_sec[i - 1];
            if (dt >= 0.30 && dt <= 1.20) // ~50 to 200 BPM
            {
                dt_sum += dt;
                valid_intervals++;
            }
        }

        if (valid_intervals > 0)
        {
            double avg_beat_sec = dt_sum / (double)valid_intervals;
            float detected_bpm = (float)(60.0 / avg_beat_sec);
            tracker->current_bpm = 0.7f * tracker->current_bpm + 0.3f * detected_bpm;
        }
    }

    // 5. Return the updated smoothed BPM
    return tracker->current_bpm;
}

/**
 * @brief Iterates over overlapping PCM audio windows, executes the FFTW transform,
 *        and updates LED band levels, classification metrics, and BPM estimates for each frame.
 *
 * @param samples Pointer to 16-bit signed PCM audio samples.
 * @param total_samples Total number of available PCM samples in samples.
 * @param window_size FFT window length in samples.
 * @param hop_size Step size in samples between consecutive sliding windows.
 * @param hann_window Precomputed Hann window coefficients of length window_size.
 * @param in FFTW real input buffer of length window_size.
 * @param out FFTW complex output buffer of length (window_size / 2 + 1).
 * @param plan Pre-configured FFTW real-to-complex execution plan.
 * @param config Validated audio configuration.
 * @param tracker Pointer to initialized TempoTracker state.
 * @param out_heights Optional output (may be NULL) receiving AUDIO_NUM_BANDS heights
 *                    [0..AUDIO_LED_MAX_HEIGHT] per window, in window order.
 * @param out_bpm Output pointer receiving the latest smoothed BPM estimate.
 * @param out_avg_rms Output array receiving averaged RMS amplitude per frequency band.
 * @param out_avg_overall_rms Output pointer receiving averaged global RMS across processed windows.
 * @param out_avg_centroid_hz Output pointer receiving averaged spectral centroid in Hz.
 * @return size_t Number of sliding window frames processed.
 */
static size_t run_window_analysis_loop(const int16_t *samples, size_t total_samples,
                                       size_t window_size, size_t hop_size,
                                       const double *hann_window,
                                       double *in, fftw_complex *out, fftw_plan plan,
                                       const AudioFormatConfig *config, TempoTracker *tracker,
                                       uint8_t *out_heights, float *out_bpm,
                                       double out_avg_rms[AUDIO_NUM_BANDS],
                                       double *out_avg_overall_rms,
                                       double *out_avg_centroid_hz)
{
    // 1. Initialize output bin count, per-band RMS scratch buffer, and frame counter
    const size_t num_bins = window_size / 2 + 1;
    double band_rms[AUDIO_NUM_BANDS] = {0.0};
    int leds[AUDIO_NUM_BANDS] = {0};
    size_t frames = 0;

    // 2. Slide across the PCM sample stream in hop_size increments
    double rms_acc[AUDIO_NUM_BANDS] = {0.0};
    double overall_rms_acc = 0.0;
    double centroid_acc = 0.0;
    for (size_t i = 0; i + window_size <= total_samples; i += hop_size)
    {
        // 3. Normalize 16-bit PCM samples to [-1.0, 1.0] and apply the Hann window
        double frame_sample_sq_sum = 0.0;
        for (size_t j = 0; j < window_size; j++)
        {
            double sample_norm = (double)samples[i + j] / 32768.0;
            frame_sample_sq_sum += sample_norm * sample_norm;
            in[j] = sample_norm * hann_window[j];
        }

        // 4. Execute the forward real-to-complex FFT transform
        fftw_execute(plan);

        // 5. Compute frame timestamp, update LED band heights, and refine BPM estimate
        double frame_time_sec = (double)i / config->sample_rate;
        double frame_centroid_hz = 0.0;
        compute_band_rms_and_leds(out, num_bins, window_size, config,
                                  band_rms, leds, &frame_centroid_hz);
        *out_bpm = estimate_bpm(tracker, band_rms, frame_time_sec, config);

        for (int b = 0; b < AUDIO_NUM_BANDS; b++)
        {
            rms_acc[b] += band_rms[b];
            if (out_heights)
            {
                out_heights[frames * AUDIO_NUM_BANDS + (size_t)b] = (uint8_t)leds[b];
            }
        }
        overall_rms_acc += sqrt(frame_sample_sq_sum / (double)window_size);
        centroid_acc += frame_centroid_hz;
        frames++;
    }

    // 6. Store averaged metrics if requested
    if (frames > 0)
    {
        double inv_frames = 1.0 / (double)frames;
        for (int b = 0; b < AUDIO_NUM_BANDS; b++)
        {
            if (out_avg_rms)
            {
                out_avg_rms[b] = rms_acc[b] * inv_frames;
            }
        }
        if (out_avg_overall_rms)
        {
            *out_avg_overall_rms = overall_rms_acc * inv_frames;
        }
        if (out_avg_centroid_hz)
        {
            *out_avg_centroid_hz = centroid_acc * inv_frames;
        }
    }

    // 6. Return total processed window count
    return frames;
}

/**
 * @brief Initializes an AudioFrameResult structure to default/zero values
 *        when no sliding windows can be analyzed.
 *
 * @param results Pointer to AudioFrameResult to reset (may be NULL).
 * @param default_bpm Fallback tempo in BPM assigned to results->bpm.
 */
static void reset_summary_defaults(AudioFrameResult *results, float default_bpm)
{
    if (!results)
    {
        return;
    }

    for (int b = 0; b < AUDIO_NUM_BANDS; b++)
    {
        results->band_rms[b] = 0.0;
    }
    results->bpm = default_bpm;
    results->overall_rms = 0.0;
    results->spectral_centroid_hz = 0.0;
    results->low_to_high_ratio = 0.0;
    results->frames_processed = 0;
}

size_t audio_hop_size(const AudioFormatConfig *config)
{
    size_t hop_size = (size_t)((double)config->fft_window_size * (1.0 - config->overlap_ratio));
    return (hop_size > 0) ? hop_size : 1;
}

int process_audio_chunk(const uint8_t *pcm_buffer, size_t num_bytes,
                        const AudioFormatConfig *config,
                        AudioFrameResult *out_results,
                        AudioWindowFrames *out_frames)
{
    if (out_frames)
    {
        out_frames->heights = NULL;
        out_frames->num_windows = 0;
    }

    // 1. Validate buffer, byte count, and loaded configuration
    if (!pcm_buffer || num_bytes == 0 || !config)
    {
        log_msg(LOG_LEVEL_ERROR, "AudioProcessor", "Invalid PCM buffer or config passed for processing");
        return -1;
    }

    // 2. Calculate total sample count from configured bit depth and channel count
    const size_t bytes_per_sample = (size_t)(config->bits_per_sample / 8) *
                                    (size_t)config->channels;
    size_t total_samples = num_bytes / bytes_per_sample;
    const int16_t *samples = (const int16_t *)pcm_buffer;

    // 3. Configure FFT window size and hop size from audio.config
    size_t window_size = config->fft_window_size;
    size_t hop_size = audio_hop_size(config);

    // 4. Ensure the buffer contains enough samples to fill at least one FFT window
    if (total_samples < window_size)
    {
        log_msg(LOG_LEVEL_WARN, "AudioProcessor",
                "Buffer size (%zu samples) is smaller than the FFT window (%zu)",
                total_samples, window_size);

        // Clean out results
        reset_summary_defaults(out_results, config->default_bpm);
        return 0;
    }

    // 5. Initialize FFTW memory buffers, window pointers, tempo state, and execution plan
    double *in = NULL;
    fftw_complex *out = NULL;
    fftw_plan plan = NULL;
    double *hann_window = NULL;
    TempoTracker tracker = {0};

    if (init_fft_resources(window_size, &in, &out, &plan) < 0)
    {
        return -1;
    }

    // 6. Create and pre-compute Hann window coefficients
    hann_window = create_hann_window(window_size);
    if (!hann_window)
    {
        free_fft_resources(in, out, plan);
        return -1;
    }

    // 7. Initialize temporal onset history and BPM tracking state
    if (init_tempo_tracker(&tracker, config->max_onset_history, config->default_bpm) < 0)
    {
        free(hann_window);
        free_fft_resources(in, out, plan);
        return -1;
    }

    // 8. Allocate one row of LED heights per sliding window if the caller wants them
    uint8_t *heights = NULL;
    size_t num_windows = (total_samples - window_size) / hop_size + 1;
    if (out_frames)
    {
        heights = (uint8_t *)calloc(num_windows * AUDIO_NUM_BANDS, sizeof(uint8_t));
        if (!heights)
        {
            log_errno(LOG_LEVEL_ERROR, "AudioProcessor", "Failed to allocate per-window LED heights");
            free_tempo_tracker(&tracker);
            free(hann_window);
            free_fft_resources(in, out, plan);
            return -1;
        }
    }

    // 9. Execute sliding-window FFT analysis, LED mapping, BPM estimation, and populate results
    double avg_band_rms[AUDIO_NUM_BANDS] = {0.0};
    double avg_overall_rms = 0.0;
    double avg_centroid_hz = 0.0;
    float bpm = config->default_bpm;

    size_t frames = run_window_analysis_loop(samples, total_samples, window_size, hop_size,
                                             hann_window, in, out, plan, config,
                                             &tracker, heights, &bpm,
                                             avg_band_rms, &avg_overall_rms, &avg_centroid_hz);

    // 10. Save results
    if (out_frames)
    {
        out_frames->heights = heights;
        out_frames->num_windows = frames;
    }

    if (out_results)
    {
        double low_energy = 0.0;
        double high_energy = 0.0;

        const double *edges = config->band_edges_hz;
        for (int b = 0; b < AUDIO_NUM_BANDS; b++)
        {
            out_results->band_rms[b] = (frames > 0) ? avg_band_rms[b] : 0.0;

            double energy = out_results->band_rms[b] * out_results->band_rms[b];
            if (edges[b + 1] <= AUDIO_LOW_BANDS_MAX_HZ)
            {
                low_energy += energy;
            }
            else if (edges[b] >= AUDIO_HIGH_BANDS_MIN_HZ)
            {
                high_energy += energy;
            }
        }

        out_results->bpm = bpm;
        out_results->overall_rms = (frames > 0) ? avg_overall_rms : 0.0;
        out_results->spectral_centroid_hz = (frames > 0) ? avg_centroid_hz : 0.0;
        out_results->low_to_high_ratio = (high_energy > 1e-12)
                                             ? (low_energy / high_energy)
                                             : low_energy;
        out_results->frames_processed = frames;
    }

    // 11. Clean up tempo tracker, Hann window, and FFTW resources
    free_tempo_tracker(&tracker);
    free(hann_window);
    free_fft_resources(in, out, plan);

    return 0;
}
