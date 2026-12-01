// ==========================================
// Worker Node Control Logic Implementation
// ==========================================

#include <stdlib.h>
#include <mpi.h>
#include <common/logger.h>
#include "crypto/cifrado.h"
#include "audio_config.h"
#include "audio_processor.h"

/**
 * @brief Receives the audio configuration broadcast by the master.
 *
 * All MPI ranks must call this collective operation in the same order as the
 * master's send function.
 *
 * @param config Pointer to the structure that will receive the configuration.
 * @return MPI_SUCCESS on success, or an MPI error code on failure.
 */
static int receive_audio_config(AudioFormatConfig *config)
{
    // 1. Ensure the worker has a valid destination buffer.
    if (!config)
    {
        return MPI_ERR_ARG;
    }

    // 2. Receive the complete configuration structure as bytes from rank 0.
    return MPI_Bcast(config, (int)sizeof(*config), MPI_BYTE, 0, MPI_COMM_WORLD);
}

/**
 * @brief Receives the XOR encryption key and its length from the Master node.
 *
 * @param rank The MPI rank ID of the current worker node (used for error logging).
 * @param out_key_len Pointer to store the received key length.
 * @return char* Dynamically allocated string containing the XOR key, or NULL on failure.
 */
char *receive_xor_key(int rank, int *out_key_len)
{
    int key_length = 0;

    // 1. Broadcast the length of the XOR key first
    MPI_Bcast(&key_length, 1, MPI_INT, 0, MPI_COMM_WORLD);

    if (key_length <= 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Received invalid key length (%d)", rank, key_length);
        return NULL;
    }

    // 2. Allocate memory for the key (+1 for safety null-terminator)
    char *xor_key = (char *)malloc(key_length + 1);
    if (!xor_key)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Failed to allocate memory for XOR key", rank);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 3. Broadcast the actual key bytes
    MPI_Bcast(xor_key, key_length, MPI_BYTE, 0, MPI_COMM_WORLD);
    xor_key[key_length] = '\0'; // Ensure null-termination

    *out_key_len = key_length;
    return xor_key;
}

/**
 * @brief Receives the chunk size, global XOR offset, and the encrypted audio fragment
 *        from the Master node via MPI Scatter and Scatterv collectives.
 *
 * @param rank The MPI rank ID of the current worker node (used for error logging).
 * @param out_chunk_size Pointer to store the received chunk size in bytes.
 * @param out_global_offset Pointer to store the received global XOR stream offset.
 * @return uint8_t* Dynamically allocated buffer containing the audio fragment, or NULL on failure.
 */
uint8_t *receive_audio_fragment(int rank, int *out_chunk_size, uint64_t *out_global_offset)
{
    int my_chunk_size = 0;
    uint64_t my_global_offset = 0;

    // 1. Receive the assigned chunk size
    MPI_Scatter(NULL, 1, MPI_INT, &my_chunk_size, 1, MPI_INT, 0, MPI_COMM_WORLD);

    // 2. Receive the global XOR stream offset
    MPI_Scatter(NULL, 1, MPI_UINT64_T, &my_global_offset, 1, MPI_UINT64_T, 0, MPI_COMM_WORLD);

    // 3. Allocate local memory for the audio chunk
    uint8_t *my_chunk = (uint8_t *)malloc(my_chunk_size);
    if (!my_chunk)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Failed to allocate memory for audio chunk (%d bytes)", rank, my_chunk_size);
        return NULL;
    }

    // 4. Receive the actual encrypted audio bytes
    MPI_Scatterv(NULL, NULL, NULL, MPI_BYTE,
                 my_chunk, my_chunk_size, MPI_BYTE,
                 0, MPI_COMM_WORLD);

    *out_chunk_size = my_chunk_size;
    *out_global_offset = my_global_offset;
    return my_chunk;
}

/**
 * @brief Sends a worker's computed AudioFrameResult to the master rank (0)
 *        using a collective MPI_Gather operation over raw bytes.
 *
 * All ranks must participate in this collective operation.
 *
 * @param local_result Pointer to the worker's computed AudioFrameResult.
 * @return int MPI_SUCCESS on success, or an MPI error code on failure.
 */
static int send_audio_results(const AudioFrameResult *local_result)
{
    // 1. Ensure the worker has a valid result structure to send.
    if (!local_result)
    {
        return MPI_ERR_ARG;
    }

    // 2. Participate in MPI_Gather toward root rank 0 sending raw struct bytes.
    return MPI_Gather(local_result, (int)sizeof(*local_result), MPI_BYTE,
                      NULL, 0, MPI_BYTE,
                      0, MPI_COMM_WORLD);
}

/**
 * @brief Sends the worker's per-window LED heights to the master (rank 0).
 *
 * Mirrors gather_window_frames() in master.c: an MPI_Gather of the byte
 * count followed by an MPI_Gatherv of the heights.
 *
 * @param frames Per-window heights computed by this worker.
 * @return int MPI_SUCCESS on success, or an MPI error code on failure.
 */
static int send_window_frames(const AudioWindowFrames *frames)
{
    int bytes = (int)(frames->num_windows * AUDIO_NUM_BANDS);
    int err = MPI_Gather(&bytes, 1, MPI_INT, NULL, 0, MPI_INT, 0, MPI_COMM_WORLD);
    if (err != MPI_SUCCESS)
    {
        return err;
    }

    return MPI_Gatherv(frames->heights, bytes, MPI_BYTE,
                       NULL, NULL, NULL, MPI_BYTE,
                       0, MPI_COMM_WORLD);
}

void run_worker_node(int rank)
{
    // 1. Receive broadcasted audio configuration
    AudioFormatConfig audio_cfg;
    if (receive_audio_config(&audio_cfg) != MPI_SUCCESS)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Failed to receive broadcasted audio configuration", rank);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 1. Receive XOR key
    int key_length = 0;
    char *xor_key = receive_xor_key(rank, &key_length);
    if (!xor_key)
    {
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 2. Receive audio chunk and metadata
    int my_chunk_size = 0;
    uint64_t my_global_offset = 0;
    uint8_t *my_chunk = receive_audio_fragment(rank, &my_chunk_size, &my_global_offset);
    if (!my_chunk)
    {
        free(xor_key);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 3. Decrypt audio chunk
    if (decrypt_buffer(my_chunk, my_chunk_size, (const uint8_t *)xor_key, key_length, my_global_offset) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Failed to decrypt audio chunk", rank);
        free(my_chunk);
        free(xor_key);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 4 Run FFT, 8-band LED mapping, and BPM estimation
    AudioFrameResult results = {0};
    AudioWindowFrames frames = {0};
    if (process_audio_chunk(my_chunk, (size_t)my_chunk_size, &audio_cfg, &results, &frames) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Audio processing failed", rank);
        free(my_chunk);
        free(xor_key);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 5. Send results to master: the summary, then the heights of every window
    if (send_audio_results(&results) != MPI_SUCCESS || send_window_frames(&frames) != MPI_SUCCESS)
    {
        log_msg(LOG_LEVEL_ERROR, "Worker", "Rank %d: Failed to gather audio result to master", rank);
        free(my_chunk);
        free(xor_key);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 6. Clean resources
    free(frames.heights);
    free(my_chunk);
    free(xor_key);
}
