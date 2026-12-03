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
 * @brief Adds a nanosecond interval to a monotonic timestamp.
 *
 * @param timestamp Base timestamp.
 * @param nanoseconds Interval to add.
 * @return Updated timestamp.
 */
static struct timespec add_nanoseconds(struct timespec timestamp,
                                       uint64_t nanoseconds)
{
    timestamp.tv_sec += (time_t)(nanoseconds / (uint64_t)NSEC_PER_SEC);
    timestamp.tv_nsec += (long)(nanoseconds % (uint64_t)NSEC_PER_SEC);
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
                               const AudioWindowFrames *frames,
                               const struct timespec *start_time)
{
    if (!audio_cfg || !stats || !frames || !frames->heights ||
        frames->num_windows == 0 || audio_cfg->sample_rate <= 0.0)
    {
        return;
    }

    // 1. Schedule one LED update for each FFT window at the configured hop interval.
    uint64_t frame_period_ns =
        (uint64_t)((double)audio_hop_size(audio_cfg) *
                   (double)NSEC_PER_SEC / audio_cfg->sample_rate);
    if (frame_period_ns == 0)
    {
        frame_period_ns = 1;
    }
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

    // 4. Allocate capture storage for the chronological frame sequence.
    uint8_t(*captured_frames)[AUDIO_MATRIX_COLS] = NULL;
    size_t captured_frame_count = 0;
    captured_frames = calloc(frames->num_windows, sizeof(*captured_frames));
    if (!captured_frames)
    {
        log_errno(LOG_LEVEL_ERROR, "MatrixDisplay", "Failed to allocate PNG capture buffer");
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
        audio_matrix_clear(matrix);
        audio_matrix_close(matrix);
        free(captured_frames);
        return;
    }
    sleep_until(&playback_start);

    // 5. Display every analyzed window in order, pacing from the shared start time.
    struct timespec frame_deadline = playback_start;
    for (size_t window = 0; window < frames->num_windows; window++)
    {
        const uint8_t *heights =
            &frames->heights[window * AUDIO_NUM_BANDS];
        for (int column = 0; column < AUDIO_MATRIX_COLS; column++)
        {
            uint8_t height = heights[column];
            levels[column] = (height > AUDIO_MATRIX_ROWS)
                                 ? AUDIO_MATRIX_ROWS
                                 : height;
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

        frame_deadline = add_nanoseconds(frame_deadline, frame_period_ns);
        sleep_until(&frame_deadline);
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
