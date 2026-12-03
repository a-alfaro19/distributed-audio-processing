// ==============================================
// ALSA WAV Playback Module
// ==============================================

#define _POSIX_C_SOURCE 200809L

#include "alsa_playback.h"

#include <alsa/asoundlib.h>
#include <common/logger.h>

#include <alloca.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define ALSA_PLAYBACK_CHUNK_FRAMES 4096u // PCM frames submitted per ALSA write block.

/**
 * @brief Maps supported PCM bit depths to their little-endian ALSA formats.
 *
 * @param bits_per_sample WAV PCM bit depth.
 * @param out_format Receives the corresponding ALSA sample format.
 * @return 0 if supported, or -1 otherwise.
 */
static int get_alsa_format(uint16_t bits_per_sample, snd_pcm_format_t *out_format)
{
    switch (bits_per_sample)
    {
    case 8:
        *out_format = SND_PCM_FORMAT_U8;
        return 0;
    case 16:
        *out_format = SND_PCM_FORMAT_S16_LE;
        return 0;
    case 24:
        *out_format = SND_PCM_FORMAT_S24_3LE;
        return 0;
    case 32:
        *out_format = SND_PCM_FORMAT_S32_LE;
        return 0;
    default:
        errno = ENOTSUP;
        return -1;
    }
}

/**
 * @brief Waits for an optional absolute playback start time.
 *
 * @param start_time CLOCK_MONOTONIC deadline, or NULL for immediate playback.
 * @return 0 on success, or -1 if the monotonic wait fails.
 */
static int wait_for_start_time(const struct timespec *start_time)
{
    if (!start_time)
    {
        return 0;
    }

    int result;
    do
    {
        result = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
                                 start_time, NULL);
    } while (result == EINTR);

    if (result != 0)
    {
        errno = result;
        return -1;
    }
    return 0;
}

/**
 * @brief Logs an ALSA error and converts it to a regular module failure.
 *
 * @param operation Description of the failed ALSA operation.
 * @param alsa_error Negative ALSA error code.
 * @return Always -1.
 */
static int log_alsa_error(const char *operation, int alsa_error)
{
    log_msg(LOG_LEVEL_ERROR, "AlsaPlayback", "%s: %s",
            operation, snd_strerror(alsa_error));
    errno = EIO;
    return -1;
}

int alsa_playback_play_wav(const char *wav_path,
                           const WavPcmInfo *wav_info,
                           const struct timespec *start_time)
{
    if (!wav_path || !wav_info || wav_info->audio_format != 1 ||
        wav_info->channels == 0 || wav_info->sample_rate == 0 ||
        wav_info->data_size == 0 || wav_info->block_align == 0 ||
        wav_info->data_size % wav_info->block_align != 0)
    {
        errno = EINVAL;
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Invalid WAV playback data");
        return -1;
    }

    if (wav_info->data_offset > (uint64_t)INT64_MAX)
    {
        errno = EOVERFLOW;
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "WAV data offset is too large");
        return -1;
    }

    // 1. Open the WAV file and position the stream at its PCM data chunk.
    FILE *wav_file = fopen(wav_path, "rb");
    if (!wav_file)
    {
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Failed to open reconstructed WAV");
        return -1;
    }

    if (fseeko(wav_file, (off_t)wav_info->data_offset, SEEK_SET) < 0)
    {
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Failed to seek to WAV PCM data");
        fclose(wav_file);
        return -1;
    }

    // 2. Match the WAV bit depth to the corresponding ALSA sample format.
    snd_pcm_format_t sample_format;
    if (get_alsa_format(wav_info->bits_per_sample, &sample_format) < 0)
    {
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Unsupported WAV sample format");
        fclose(wav_file);
        return -1;
    }

    // 3. Open ALSA and configure its hardware parameters from the WAV metadata.
    snd_pcm_t *pcm = NULL;
    int alsa_result = snd_pcm_open(&pcm, "default",
                                   SND_PCM_STREAM_PLAYBACK, 0);
    if (alsa_result < 0)
    {
        fclose(wav_file);
        return log_alsa_error("Failed to open the default playback device",
                              alsa_result);
    }

    snd_pcm_hw_params_t *hardware_params;
    snd_pcm_hw_params_alloca(&hardware_params);
    alsa_result = snd_pcm_hw_params_any(pcm, hardware_params);
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_hw_params_set_access(
            pcm, hardware_params, SND_PCM_ACCESS_RW_INTERLEAVED);
    }
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_hw_params_set_format(
            pcm, hardware_params, sample_format);
    }
    unsigned int channels = wav_info->channels;
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_hw_params_set_channels(
            pcm, hardware_params, channels);
    }
    unsigned int sample_rate = wav_info->sample_rate;
    int direction = 0;
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_hw_params_set_rate_near(
            pcm, hardware_params, &sample_rate, &direction);
    }
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_hw_params(pcm, hardware_params);
    }
    if (alsa_result < 0)
    {
        fclose(wav_file);
        snd_pcm_close(pcm);
        return log_alsa_error("Failed to configure the playback device",
                              alsa_result);
    }

    if (sample_rate != wav_info->sample_rate)
    {
        log_msg(LOG_LEVEL_WARN, "AlsaPlayback",
                "Device adjusted the WAV sample rate from %u to %u Hz",
                wav_info->sample_rate, sample_rate);
    }

    // 4. Set the playback start threshold and prepare the PCM device.
    snd_pcm_sw_params_t *software_params;
    snd_pcm_sw_params_alloca(&software_params);
    alsa_result = snd_pcm_sw_params_current(pcm, software_params);
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_sw_params_set_start_threshold(
            pcm, software_params, 1);
    }
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_sw_params(pcm, software_params);
    }
    if (alsa_result >= 0)
    {
        alsa_result = snd_pcm_prepare(pcm);
    }
    if (alsa_result < 0)
    {
        fclose(wav_file);
        snd_pcm_close(pcm);
        return log_alsa_error("Failed to prepare the playback device",
                              alsa_result);
    }

    // 5. Allocate a reusable PCM buffer before waiting for the shared start time.
    size_t frame_bytes = wav_info->block_align;
    if (ALSA_PLAYBACK_CHUNK_FRAMES > SIZE_MAX / frame_bytes)
    {
        errno = EOVERFLOW;
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Playback buffer size overflow");
        fclose(wav_file);
        snd_pcm_close(pcm);
        return -1;
    }
    size_t buffer_capacity = ALSA_PLAYBACK_CHUNK_FRAMES * frame_bytes;
    uint8_t *buffer = malloc(buffer_capacity);
    if (!buffer)
    {
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Failed to allocate playback buffer");
        fclose(wav_file);
        snd_pcm_close(pcm);
        return -1;
    }

    if (wait_for_start_time(start_time) < 0)
    {
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback",
                  "Failed while waiting for the synchronized start time");
        free(buffer);
        fclose(wav_file);
        snd_pcm_close(pcm);
        return -1;
    }

    // 6. Submit bounded PCM blocks, handling partial writes and recoverable errors.
    uint64_t remaining_frames = wav_info->data_size / frame_bytes;
    int playback_result = 0;
    while (remaining_frames > 0)
    {
        size_t frames_to_read = remaining_frames < ALSA_PLAYBACK_CHUNK_FRAMES
                                    ? (size_t)remaining_frames
                                    : ALSA_PLAYBACK_CHUNK_FRAMES;
        size_t bytes_to_read = frames_to_read * frame_bytes;
        size_t bytes_read = fread(buffer, 1, bytes_to_read, wav_file);
        if (bytes_read != bytes_to_read)
        {
            errno = ferror(wav_file) ? EIO : EINVAL;
            log_errno(LOG_LEVEL_ERROR, "AlsaPlayback",
                      "Failed to read the complete WAV PCM data");
            playback_result = -1;
            break;
        }

        snd_pcm_uframes_t frames_remaining = (snd_pcm_uframes_t)frames_to_read;
        const uint8_t *frame_data = buffer;
        while (frames_remaining > 0)
        {
            snd_pcm_sframes_t written = snd_pcm_writei(pcm, frame_data,
                                                       frames_remaining);
            if (written < 0)
            {
                alsa_result = snd_pcm_recover(pcm, (int)written, 1);
                if (alsa_result < 0)
                {
                    playback_result = log_alsa_error(
                        "Failed to recover from an ALSA playback error",
                        alsa_result);
                    break;
                }
                continue;
            }
            if (written == 0)
            {
                playback_result = log_alsa_error(
                    "ALSA accepted zero playback frames", -EIO);
                break;
            }

            size_t written_frames = (size_t)written;
            frame_data += written_frames * frame_bytes;
            frames_remaining -= (snd_pcm_uframes_t)written_frames;
        }
        if (playback_result < 0)
        {
            break;
        }
        remaining_frames -= frames_to_read;
    }

    free(buffer);
    // 7. Wait for queued samples to finish, then release the ALSA and file handles.
    if (playback_result == 0)
    {
        alsa_result = snd_pcm_drain(pcm);
        if (alsa_result < 0)
        {
            playback_result = log_alsa_error("Failed to drain playback audio",
                                             alsa_result);
        }
    }
    if (playback_result < 0)
    {
        snd_pcm_drop(pcm);
    }
    alsa_result = snd_pcm_close(pcm);
    if (alsa_result < 0 && playback_result == 0)
    {
        playback_result = log_alsa_error("Failed to close the playback device",
                                         alsa_result);
    }
    if (fclose(wav_file) != 0 && playback_result == 0)
    {
        log_errno(LOG_LEVEL_ERROR, "AlsaPlayback", "Failed to close reconstructed WAV");
        playback_result = -1;
    }

    return playback_result;
}
