// ==============================================
// Received WAV Reconstruction Module
// ==============================================

#define _POSIX_C_SOURCE 200809L

#include "wav_reconstruction.h"

#include <common/logger.h>
#include <crypto/cifrado.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static uint16_t read_u16_le(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

/**
 * @brief Parses the RIFF chunks and validates the PCM data layout.
 *
 * @param wav_bytes Decrypted WAV contents.
 * @param byte_count Number of bytes in @p wav_bytes.
 * @param out_info Receives the parsed PCM format and data-chunk details.
 * @return 0 on success, or -1 if the RIFF/WAVE data is malformed or unsupported.
 */
static int parse_pcm_wav(const uint8_t *wav_bytes, size_t byte_count,
                         WavPcmInfo *out_info)
{
    if (byte_count < 12 ||
        memcmp(wav_bytes, "RIFF", 4) != 0 ||
        memcmp(wav_bytes + 8, "WAVE", 4) != 0)
    {
        errno = EINVAL;
        return -1;
    }

    uint64_t riff_end = (uint64_t)read_u32_le(wav_bytes + 4) + 8u;
    if (riff_end < 12u || riff_end > byte_count)
    {
        errno = EINVAL;
        return -1;
    }

    WavPcmInfo info = {0};
    int found_format = 0;
    int found_data = 0;
    uint64_t position = 12;

    while (position + 8u <= riff_end)
    {
        const uint8_t *chunk_header = &wav_bytes[(size_t)position];
        uint32_t chunk_size = read_u32_le(chunk_header + 4);
        uint64_t chunk_data_offset = position + 8u;
        uint64_t chunk_end = chunk_data_offset + chunk_size;

        if (chunk_end > riff_end)
        {
            errno = EINVAL;
            return -1;
        }

        if (memcmp(chunk_header, "fmt ", 4) == 0)
        {
            if (found_format || chunk_size < 16u)
            {
                errno = EINVAL;
                return -1;
            }

            const uint8_t *format = &wav_bytes[(size_t)chunk_data_offset];
            info.audio_format = read_u16_le(format);
            info.channels = read_u16_le(format + 2);
            info.sample_rate = read_u32_le(format + 4);
            info.block_align = read_u16_le(format + 12);
            info.bits_per_sample = read_u16_le(format + 14);
            found_format = 1;
        }
        else if (memcmp(chunk_header, "data", 4) == 0)
        {
            if (found_data)
            {
                errno = ENOTSUP;
                return -1;
            }

            info.data_offset = chunk_data_offset;
            info.data_size = chunk_size;
            found_data = 1;
        }

        position = chunk_end + (chunk_size & 1u);
        if (position > riff_end)
        {
            errno = EINVAL;
            return -1;
        }
    }

    if (position != riff_end ||
        !found_format || !found_data ||
        info.audio_format != 1 ||
        info.channels == 0 ||
        info.sample_rate == 0 ||
        (info.bits_per_sample != 8 &&
         info.bits_per_sample != 16 &&
         info.bits_per_sample != 24 &&
         info.bits_per_sample != 32))
    {
        errno = ENOTSUP;
        return -1;
    }

    uint32_t expected_block_align =
        (uint32_t)info.channels * (uint32_t)(info.bits_per_sample / 8u);
    if (expected_block_align == 0 ||
        expected_block_align != info.block_align ||
        info.data_size == 0 ||
        info.data_size % info.block_align != 0)
    {
        errno = EINVAL;
        return -1;
    }

    *out_info = info;
    return 0;
}

/**
 * @brief Creates the destination directory if needed and verifies its type.
 *
 * @param directory Path to the WAV output directory.
 * @return 0 if the directory exists or was created, or -1 on error.
 */
static int ensure_output_directory(const char *directory)
{
    if (mkdir(directory, 0755) == 0 || errno == EEXIST)
    {
        struct stat directory_stat;
        if (stat(directory, &directory_stat) < 0)
        {
            return -1;
        }
        if (!S_ISDIR(directory_stat.st_mode))
        {
            errno = ENOTDIR;
            return -1;
        }
        return 0;
    }
    return -1;
}

/**
 * @brief Writes all decrypted WAV bytes, retrying interrupted system calls.
 *
 * @param file_descriptor Open destination file descriptor.
 * @param wav_bytes Decrypted WAV contents.
 * @param byte_count Number of bytes to write.
 * @return 0 on success, or -1 on a write failure.
 */
static int write_all(int file_descriptor, const uint8_t *wav_bytes,
                     size_t byte_count)
{
    size_t written = 0;
    while (written < byte_count)
    {
        ssize_t result = write(file_descriptor, wav_bytes + written,
                               byte_count - written);
        if (result < 0 && errno == EINTR)
        {
            continue;
        }
        if (result <= 0)
        {
            if (result == 0)
            {
                errno = EIO;
            }
            return -1;
        }
        written += (size_t)result;
    }
    return 0;
}

int wav_reconstruction_create(const uint8_t *encrypted_bytes,
                              size_t byte_count,
                              const uint8_t *key,
                              size_t key_length,
                              uint64_t xor_offset,
                              const char *output_directory,
                              char *output_path,
                              size_t output_path_capacity,
                              WavPcmInfo *out_info)
{
    if (!encrypted_bytes || byte_count == 0 || !key || key_length == 0 ||
        !output_directory || output_directory[0] == '\0' ||
        !output_path || output_path_capacity == 0 || !out_info)
    {
        errno = EINVAL;
        return -1;
    }
    output_path[0] = '\0';

    uint8_t *wav_bytes = malloc(byte_count);
    if (!wav_bytes)
    {
        return -1;
    }
    memcpy(wav_bytes, encrypted_bytes, byte_count);

    if (decrypt_buffer(wav_bytes, byte_count, key, key_length, xor_offset) < 0)
    {
        free(wav_bytes);
        return -1;
    }

    WavPcmInfo info;
    if (parse_pcm_wav(wav_bytes, byte_count, &info) < 0)
    {
        free(wav_bytes);
        return -1;
    }

    if (ensure_output_directory(output_directory) < 0)
    {
        free(wav_bytes);
        return -1;
    }

    struct timespec now;
    struct tm local_time;
    if (clock_gettime(CLOCK_REALTIME, &now) < 0)
    {
        free(wav_bytes);
        return -1;
    }
    if (localtime_r(&now.tv_sec, &local_time) == NULL)
    {
        free(wav_bytes);
        errno = EOVERFLOW;
        return -1;
    }

    char timestamp[32];
    if (strftime(timestamp, sizeof(timestamp), "%Y%m%d_%H%M%S",
                 &local_time) == 0)
    {
        free(wav_bytes);
        errno = EOVERFLOW;
        return -1;
    }

    int path_length = snprintf(output_path, output_path_capacity,
                               "%s/received_audio_%s_%09ld_pid%ld.wav",
                               output_directory, timestamp, now.tv_nsec,
                               (long)getpid());
    if (path_length < 0 || (size_t)path_length >= output_path_capacity)
    {
        output_path[0] = '\0';
        free(wav_bytes);
        errno = ENAMETOOLONG;
        return -1;
    }

    int file_descriptor = open(output_path,
                               O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                               0644);
    if (file_descriptor < 0)
    {
        output_path[0] = '\0';
        free(wav_bytes);
        return -1;
    }

    int result = write_all(file_descriptor, wav_bytes, byte_count);
    int saved_errno = errno;
    if (close(file_descriptor) < 0 && result == 0)
    {
        result = -1;
        saved_errno = errno;
    }
    free(wav_bytes);

    if (result < 0)
    {
        unlink(output_path);
        output_path[0] = '\0';
        errno = saved_errno;
        return -1;
    }

    *out_info = info;
    log_msg(LOG_LEVEL_INFO, "WavReconstruction",
            "Saved reconstructed audio to %s", output_path);
    return 0;
}
