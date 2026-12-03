// ==============================================
// 8x8 LED Matrix Real-Time Display Implementation
// ==============================================

#define _POSIX_C_SOURCE 200809L

#include "led_matrix_display.h"
#include "png_capture.h"

#include <errno.h>
#include <stdlib.h>
#include <time.h>
#include <lib/libaudio.h>
#include <common/logger.h>

_Static_assert(AUDIO_NUM_BANDS == AUDIO_MATRIX_COLS, "one frequency band per matrix column");
_Static_assert(AUDIO_LED_MAX_HEIGHT == AUDIO_MATRIX_ROWS, "LED heights must span the matrix rows");

#define NSEC_PER_SEC 1000000000LL

/**
 * @brief Sleeps until an absolute CLOCK_MONOTONIC deadline.
 *
 * @param deadline Target monotonic timestamp.
 */
static void sleep_until(const struct timespec *deadline)
{
    int result;
    do
    {
        result = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
                                 deadline, NULL);
    } while (result == EINTR);

    if (result != 0)
    {
        errno = result;
        log_errno(LOG_LEVEL_WARN, "MatrixDisplay", "Failed to wait for frame deadline");
    }
}

/**
 * @brief Adds a microsecond interval to a monotonic timestamp.
 *
 * @param timestamp Base timestamp.
 * @param microseconds Interval to add.
 * @return Updated timestamp.
 */
static struct timespec add_microseconds(struct timespec timestamp,
                                        uint64_t microseconds)
{
    timestamp.tv_sec += (time_t)(microseconds / 1000000ULL);
    timestamp.tv_nsec += (long)((microseconds % 1000000ULL) * 1000ULL);
    if (timestamp.tv_nsec >= 1000000000L)
    {
        timestamp.tv_sec++;
        timestamp.tv_nsec -= 1000000000L;
    }
    return timestamp;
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
                               const AudioFrameResult *results,
                               int num_results,
                               uint64_t pcm_bytes,
                               uint32_t sample_rate,
                               uint16_t block_align,
                               const struct timespec *start_time)
{
    if (!audio_cfg || !stats || sample_rate == 0 ||
        block_align == 0 || pcm_bytes == 0)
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

    // 3. Compute the number of PCM sample frames from the WAV data chunk.
    uint64_t total_samples = pcm_bytes / block_align;

    // 4. Choose a target frame cadence from BPM, then fit it to the audio duration.
    uint64_t duration_us =
        (total_samples / sample_rate) * 1000000ULL +
        ((total_samples % sample_rate) * 1000000ULL) / sample_rate;
    uint64_t target_step_us = 50000ULL;

    uint8_t levels[AUDIO_MATRIX_COLS];
    for (size_t w = 0; w < frames->num_windows; w++)
    {
        const uint8_t *heights = &frames->heights[w * AUDIO_NUM_BANDS];
        for (int c = 0; c < AUDIO_MATRIX_COLS; c++)
        {
            target_step_us = bpm_step_us;
        }
    }

    size_t num_steps = (size_t)((duration_us + target_step_us - 1u) /
                                target_step_us);
    if (num_steps == 0 && total_samples > 0)
    {
        num_steps = 1;
    }
    uint64_t step_us = (num_steps > 0) ? duration_us / num_steps : target_step_us;
    if (step_us == 0 && num_steps > 0)
    {
        step_us = 1;
    }

    // 5. Stream frame levels to the matrix while respecting pacing.
    uint8_t(*captured_frames)[AUDIO_MATRIX_COLS] = NULL;
    size_t captured_frame_count = 0;
    if (num_steps > 0)
    {
        captured_frames = calloc(num_steps, sizeof(*captured_frames));
        if (!captured_frames)
        {
            log_errno(LOG_LEVEL_ERROR, "MatrixDisplay", "Failed to allocate PNG capture buffer");
        }
    }

    uint8_t levels[AUDIO_MATRIX_COLS] = {0};
    struct timespec playback_start;
    if (start_time)
    {
        playback_start = *start_time;
    }
    else if (clock_gettime(CLOCK_MONOTONIC, &playback_start) < 0)
    {
        log_errno(LOG_LEVEL_ERROR, "MatrixDisplay", "Failed to read monotonic clock");
        playback_start = (struct timespec){0};
    }
    sleep_until(&playback_start);

    for (size_t s = 0; s < num_steps; s++)
    {
        if (results && num_results > 0)
        {
            size_t result_index = (s * (size_t)num_results) / num_steps;
            const AudioFrameResult *src = &results[result_index];
            for (int c = 0; c < AUDIO_MATRIX_COLS; c++)
            {
                int raw = src->led_heights[c % AUDIO_NUM_BANDS];
                uint8_t val = (raw > 0) ? (uint8_t)raw : 0u;
                levels[c] = (val > AUDIO_MATRIX_ROWS) ? AUDIO_MATRIX_ROWS : val;
            }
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
        else if (captured_frames)
        {
            for (int c = 0; c < AUDIO_MATRIX_COLS; c++)
            {
                captured_frames[captured_frame_count][c] = levels[c];
            }
            captured_frame_count++;
        }

        if (step_us > 0)
        {
            struct timespec frame_deadline =
                add_microseconds(playback_start, (s + 1u) * step_us);
            sleep_until(&frame_deadline);
        }
    }

    // 5. Clear LEDs and release the device handle.
    audio_matrix_clear(matrix);
    audio_matrix_close(matrix);

    const char *capture_directory = getenv("LED_MATRIX_CAPTURE_DIR");
    if (!capture_directory || capture_directory[0] == '\0')
    {
        capture_directory = "captures";
    }

    if (captured_frame_count > 0 &&
        png_capture_write_frames(&captured_frames[0][0],
                                 captured_frame_count, capture_directory) < 0)
    {
        log_errno(LOG_LEVEL_ERROR, "PngCapture", "Failed to save LED matrix evidence");
    }
    free(captured_frames);
}
