// ==============================================
// Received WAV Reconstruction Module
// ==============================================

#ifndef WAV_RECONSTRUCTION_H
#define WAV_RECONSTRUCTION_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief PCM format and data-chunk details parsed from a WAV file.
 */
typedef struct
{
    uint16_t audio_format; /**< WAV encoding identifier; 1 means integer PCM. */
    uint16_t channels; /**< Number of interleaved audio channels. */
    uint32_t sample_rate; /**< Samples per second for each channel. */
    uint16_t bits_per_sample; /**< Bit depth of each PCM sample. */
    uint16_t block_align; /**< Bytes per complete sample frame. */
    uint64_t data_offset; /**< Byte offset of the PCM data inside the WAV file. */
    uint64_t data_size; /**< Number of PCM data bytes. */
} WavPcmInfo;

/**
 * @brief Decrypts a received WAV copy, validates its PCM chunks, and saves it.
 *
 * The encrypted input remains unchanged. The output path is created inside the
 * requested directory and is returned in @p output_path.
 *
 * @param encrypted_bytes Encrypted WAV bytes received from the client.
 * @param byte_count Number of bytes in the encrypted WAV.
 * @param key XOR key used by the client.
 * @param key_length Number of bytes in @p key.
 * @param xor_offset Offset of the WAV payload in the client's XOR stream.
 * @param output_directory Directory for the reconstructed WAV file.
 * @param output_path Buffer that receives the generated file path.
 * @param output_path_capacity Capacity of @p output_path in bytes.
 * @param out_info Receives the WAV PCM format and data-chunk details.
 * @return 0 on success, or -1 on failure with errno set.
 */
int wav_reconstruction_create(const uint8_t *encrypted_bytes,
                              size_t byte_count,
                              const uint8_t *key,
                              size_t key_length,
                              uint64_t xor_offset,
                              const char *output_directory,
                              char *output_path,
                              size_t output_path_capacity,
                              WavPcmInfo *out_info);

#endif /* WAV_RECONSTRUCTION_H */
