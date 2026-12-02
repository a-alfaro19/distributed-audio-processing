// ==============================================
// 8x8 LED Matrix Real-Time Display Implementation
// ==============================================

#define _POSIX_C_SOURCE 200809L

#include "led_matrix_display.h"

#include <errno.h>
#include <time.h>
#include <lib/libaudio.h>
#include <common/logger.h>

_Static_assert(AUDIO_NUM_BANDS == AUDIO_MATRIX_COLS, "one frequency band per matrix column");
_Static_assert(AUDIO_LED_MAX_HEIGHT == AUDIO_MATRIX_ROWS, "LED heights must span the matrix rows");

#define NSEC_PER_SEC 1000000000LL

/**
 * @brief Returns @p start advanced by @p offset_ns nanoseconds.
 */
static struct timespec timespec_add_ns(struct timespec start, long long offset_ns)
{
    long long total_ns = (long long)start.tv_nsec + offset_ns % NSEC_PER_SEC;
    start.tv_sec += (time_t)(offset_ns / NSEC_PER_SEC + total_ns / NSEC_PER_SEC);
    start.tv_nsec = (long)(total_ns % NSEC_PER_SEC);
    return start;
}

/**
 * @brief Sleeps until an absolute CLOCK_MONOTONIC deadline, retrying on EINTR.
 *
 * Waiting for absolute deadlines keeps the matrix in step with the audio:
 * the time spent sending each frame does not accumulate as drift.
 *
 * @param deadline Absolute monotonic time to wake up at.
 */
static void sleep_until(const struct timespec *deadline)
{
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, deadline, NULL) == EINTR)
    {
    }
}

/**
 * @brief Resolves and clamps the matrix refresh interval in milliseconds.
 *
 * @param refresh_interval_ms Consolidated refresh interval from audio stats.
 * @param bpm                 Consolidated tempo estimate in BPM.
 * @return Clamped refresh period in [AUDIO_MATRIX_REFRESH_MIN_MS, AUDIO_MATRIX_REFRESH_MAX_MS].
 */
static unsigned clamp_refresh_ms(double refresh_interval_ms, double bpm)
{
    double target_ms = refresh_interval_ms;

    // Derive a sixteenth-note-like refresh interval from BPM if no explicit interval is set.
    if (target_ms <= 0.0 && bpm > 0.0)
    {
        target_ms = (60000.0 / bpm) / 4.0;
    }

    // Fallback default refresh interval when neither refresh_interval_ms nor BPM is valid.
    if (target_ms <= 0.0)
    {
        target_ms = 50.0;
    }

    if (target_ms < AUDIO_MATRIX_REFRESH_MIN_MS)
    {
        return AUDIO_MATRIX_REFRESH_MIN_MS;
    }
    if (target_ms > AUDIO_MATRIX_REFRESH_MAX_MS)
    {
        return AUDIO_MATRIX_REFRESH_MAX_MS;
    }

    return (unsigned)target_ms;
}

/**
 * @brief Clamps a per-step decay value into the uint8_t range [0, 255].
 *
 * @param decay_per_step Consolidated decay factor.
 * @return Clamped decay value suitable for audio_matrix_set_timing().
 */
static uint8_t clamp_decay_u8(double decay_per_step)
{
    if (decay_per_step <= 0.0)
    {
        return 0;
    }
    if (decay_per_step >= 255.0)
    {
        return 255;
    }
    return (uint8_t)decay_per_step;
}

void led_matrix_display_stream(const AudioFormatConfig *audio_cfg,
                               const GlobalAudioStats *stats,
                               const AudioWindowFrames *frames)
{
    if (!audio_cfg || !stats || !frames || !frames->heights ||
        frames->num_windows == 0 || audio_cfg->sample_rate <= 0.0)
    {
        return;
    }

    // 1. One frame per FFT window: a new window starts every hop_size samples.
    long long frame_period_ns = (long long)((double)audio_hop_size(audio_cfg) * 1e9 / audio_cfg->sample_rate);
    log_msg(LOG_LEVEL_INFO, "MatrixDisplay", "Playing %zu frames, one every %.1f ms",
            frames->num_windows, (double)frame_period_ns / 1e6);

    // 2. Open the 8x8 LED matrix handle.
    audio_matrix *matrix = audio_matrix_open(NULL);
    if (!matrix)
    {
        log_errno(LOG_LEVEL_WARN, "MatrixDisplay", "LED matrix unavailable");
        return;
    }

    // 3. The tempo drives how the bars fall between frames (firmware-side decay).
    unsigned refresh_ms = clamp_refresh_ms(stats->refresh_interval_ms, stats->global_bpm);
    uint8_t decay = clamp_decay_u8(stats->decay_per_step);
    if (audio_matrix_set_timing(matrix, refresh_ms, decay) != 0)
    {
        log_errno(LOG_LEVEL_WARN, "MatrixDisplay", "Failed to set matrix timing");
    }

    // 4. Show the frames in time order, each at its own absolute deadline.
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    uint8_t levels[AUDIO_MATRIX_COLS];
    for (size_t w = 0; w < frames->num_windows; w++)
    {
        const uint8_t *heights = &frames->heights[w * AUDIO_NUM_BANDS];
        for (int c = 0; c < AUDIO_MATRIX_COLS; c++)
        {
            levels[c] = (heights[c] > AUDIO_MATRIX_ROWS) ? AUDIO_MATRIX_ROWS : heights[c];
        }

        if (audio_matrix_show_levels(matrix, levels) != 0)
        {
            // Stop immediately if the USB/matrix device was disconnected.
            if (errno == ENODEV)
            {
                log_msg(LOG_LEVEL_ERROR, "MatrixDisplay", "Device disconnected, stopping playback");
                break;
            }
            log_errno(LOG_LEVEL_WARN, "MatrixDisplay", "Failed to send frame levels");
        }

        struct timespec deadline = timespec_add_ns(start, (long long)(w + 1) * frame_period_ns);
        sleep_until(&deadline);
    }

    // 5. Clear LEDs and release the device handle.
    audio_matrix_clear(matrix);
    audio_matrix_close(matrix);
}
