// ==========================================
// Master Node Control Logic Implementation
// ==========================================

#include <mpi.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <inttypes.h>
#include <sys/socket.h>
#include <common/logger.h>
#include "master.h"
#include "socket_server.h"
#include "audio_config.h"
#include "audio_processor.h"
#include "audio_classifier.h"
#include "audio_fragments.h"
#include "led_matrix_display.h"
#include <common/byte_utils.h>
#include <crypto/cifrado.h>

#define PORT 8080
#define HEADER_SIZE 8

/**
 * @brief Sends the audio configuration from the master to all MPI ranks.
 *
 * @param config Pointer to the configuration loaded by the master.
 * @return MPI_SUCCESS on success, or an MPI error code on failure.
 */
static int send_audio_config(AudioFormatConfig *config)
{
    if (!config)
    {
        return MPI_ERR_ARG;
    }

    // Broadcast the complete configuration structure as bytes.
    return MPI_Bcast(config, (int)sizeof(*config), MPI_BYTE, 0, MPI_COMM_WORLD);
}

/**
 * @brief Reads and reconstructs the incoming WAV stream from the client.
 *
 * @param client_fd Connected client socket descriptor.
 * @param key XOR encryption key bytes.
 * @param key_len Length of the XOR key.
 * @param out_encrypted_buffer Pointer to the buffer pointer that will be dynamically allocated.
 * @param out_size Pointer to store the received file size in bytes.
 * @return int 0 on success, or -1 on error.
 */
static int read_audio_stream(int client_fd, const uint8_t *key, size_t key_len,
                             uint8_t **out_encrypted_buffer, uint64_t *out_size)
{
    uint8_t header[HEADER_SIZE];
    uint64_t audio_file_size = 0;
    uint8_t *audio_encrypted_buffer = NULL;

    // Receive the size of the incoming audio file
    if (receive_exact_bytes(client_fd, (char *)header, HEADER_SIZE) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to receive encrypted size header");
        return -1;
    }

    // Decrypt the received file size
    if (decrypt_buffer(header, HEADER_SIZE, key, key_len, 0) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Invalid or corrupted audio file size");
        return -1;
    }

    // Reconstruct the 64-bit audio size from Big-Endian
    audio_file_size = bytes_to_uint64_be(header);
    if (audio_file_size == 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Invalid audio file size (0 bytes)");
        return -1;
    }

    // Allocate memory buffer && receive the audio stream
    audio_encrypted_buffer = (uint8_t *)malloc((size_t)audio_file_size);
    if (audio_encrypted_buffer == NULL)
    {
        log_errno(LOG_LEVEL_ERROR, "Master", "Memory allocation failed for audio buffer");
        return -1;
    }

    if (receive_exact_bytes(client_fd, (char *)audio_encrypted_buffer, (size_t)audio_file_size) < 0)
    {
        free(audio_encrypted_buffer);
        return -1;
    }

    *out_encrypted_buffer = audio_encrypted_buffer;
    *out_size = audio_file_size;
    return 0;
}

/**
 * @brief Distributes chunk sizes, global XOR offsets, and ciphered audio fragments
 *        to all cluster nodes (including the master) using MPI collective operations.
 *
 * @param audio_buffer Pointer to the full ciphered audio buffer in master's RAM.
 * @param xor_key Pointer to the XOR encryption key string.
 * @param key_len Length of the XOR encryption key in bytes.
 * @param sendcounts Array containing the chunk size for each node.
 * @param displs Array containing the buffer displacements for MPI_Scatterv.
 * @param offsets Array containing the global XOR stream offsets for each node.
 * @param out_my_chunk Pointer to store the allocated local chunk buffer for the master.
 * @param out_my_chunk_size Pointer to store the master's local chunk size.
 * @param out_my_global_offset Pointer to store the master's global XOR offset.
 * @return int 0 on success, or -1 on failure.
 */
static int distribute_audio_work(const uint8_t *audio_buffer, const char *xor_key, size_t key_len,
                                 const int *sendcounts, const int *displs, const uint64_t *offsets,
                                 uint8_t **out_my_chunk, int *out_my_chunk_size, uint64_t *out_my_global_offset)
{
    int my_chunk_size = 0;
    uint64_t my_global_offset = 0;

    // 1. Broadcast the XOR key length and the key itself to all workers
    int key_length = (int)key_len;
    MPI_Bcast(&key_length, 1, MPI_INT, 0, MPI_COMM_WORLD);
    MPI_Bcast((void *)xor_key, key_length, MPI_BYTE, 0, MPI_COMM_WORLD);

    // 2. Send each node its assigned chunk size
    MPI_Scatter((void *)sendcounts, 1, MPI_INT, &my_chunk_size, 1, MPI_INT, 0, MPI_COMM_WORLD);

    // 3. Send each node its global XOR stream offset
    MPI_Scatter((void *)offsets, 1, MPI_UINT64_T, &my_global_offset, 1, MPI_UINT64_T, 0, MPI_COMM_WORLD);

    // Allocate local memory for this node's chunk
    uint8_t *my_chunk = (uint8_t *)malloc(my_chunk_size);
    if (!my_chunk)
    {
        log_errno(LOG_LEVEL_ERROR, "Master", "Failed to allocate memory for local audio chunk");
        return -1;
    }

    // 4. Send the corresponding encrypted audio payload bytes to each node
    MPI_Scatterv((void *)audio_buffer, (int *)sendcounts, (int *)displs, MPI_BYTE,
                 my_chunk, my_chunk_size, MPI_BYTE,
                 0, MPI_COMM_WORLD);

    *out_my_chunk = my_chunk;
    *out_my_chunk_size = my_chunk_size;
    *out_my_global_offset = my_global_offset;
    return 0;
}

/**
 * @brief Decrypts and analyzes the audio chunk assigned to the master node.
 *
 * @param chunk            Pointer to the encrypted audio chunk buffer.
 * @param chunk_size       Size of the chunk buffer in bytes.
 * @param xor_key          XOR decryption key bytes.
 * @param key_len          Length of the XOR key in bytes.
 * @param global_offset    Global XOR stream offset for this chunk.
 * @param processor_config Audio format and DSP configuration.
 * @param out_result       Output structure receiving the local audio analysis results.
 * @param out_frames       Output receiving the LED heights of every local window.
 * @return int 0 on success, or -1 on decryption or processing failure.
 */
static int process_local_audio_chunk(uint8_t *chunk,
                                     int chunk_size,
                                     const uint8_t *xor_key,
                                     size_t key_len,
                                     uint64_t global_offset,
                                     const AudioFormatConfig *processor_config,
                                     AudioFrameResult *out_result,
                                     AudioWindowFrames *out_frames)
{
    if (!chunk || chunk_size <= 0 || !xor_key || key_len == 0 || !processor_config || !out_result ||
        !out_frames)
    {
        return -1;
    }

    // 1. Decrypt audio chunk using its global stream offset
    if (decrypt_buffer(chunk, chunk_size, xor_key, key_len, global_offset) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to decrypt audio chunk.");
        return -1;
    }

    // 2. Run FFT, 8-band LED mapping, and BPM estimation
    memset(out_result, 0, sizeof(*out_result));
    if (process_audio_chunk(chunk, (size_t)chunk_size, processor_config, out_result, out_frames) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Audio processing failed.");
        return -1;
    }

    return 0;
}

/**
 * @brief Collects AudioFrameResult structures from all ranks in MPI_COMM_WORLD
 *        into a sequentially ordered array on the master process.
 *
 * @param local_result Pointer to the master rank's own computed AudioFrameResult.
 * @param cluster_size Total number of MPI processes in MPI_COMM_WORLD.
 * @param out_results Output pointer receiving a heap-allocated array of length
 *                    world_size ordered by rank [0 .. world_size - 1].
 * @return int MPI_SUCCESS on success, or an MPI error code on failure.
 */
int gather_audio_results(const AudioFrameResult *local_result,
                         int cluster_size,
                         AudioFrameResult **out_results)
{
    int rank = 0;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);

    if (rank != 0 || !local_result || cluster_size <= 0 || !out_results)
    {
        return MPI_ERR_ARG;
    }

    // Allocate contiguous array to store one AudioFrameResult per rank.
    AudioFrameResult *gathered = (AudioFrameResult *)calloc((size_t)cluster_size, sizeof(AudioFrameResult));
    if (!gathered)
    {
        return MPI_ERR_NO_MEM;
    }

    // Gather raw struct bytes from all ranks into rank 0 in sequential rank order.
    int err = MPI_Gather(local_result, (int)sizeof(*local_result), MPI_BYTE,
                         gathered, (int)sizeof(*local_result), MPI_BYTE,
                         0, MPI_COMM_WORLD);
    if (err != MPI_SUCCESS)
    {
        free(gathered);
        return err;
    }

    *out_results = gathered;
    return MPI_SUCCESS;
}

/**
 * @brief Collects the per-window LED heights of every rank into one array on
 *        the master, concatenated in rank order (which is also time order,
 *        since rank i analyzed the i-th chunk of the audio).
 *
 * All ranks must participate: an MPI_Gather of the byte counts followed by an
 * MPI_Gatherv of the heights (see send_window_frames() in worker.c).
 *
 * @param local_frames Master rank's own per-window heights.
 * @param cluster_size Total number of MPI processes in MPI_COMM_WORLD.
 * @param out_all Receives the concatenated heights; the caller frees heights.
 * @return int MPI_SUCCESS on success, or an MPI error code on failure.
 */
static int gather_window_frames(const AudioWindowFrames *local_frames,
                                int cluster_size,
                                AudioWindowFrames *out_all)
{
    int local_bytes = (int)(local_frames->num_windows * AUDIO_NUM_BANDS);
    int *counts = (int *)calloc((size_t)cluster_size, sizeof(int));
    int *displs = (int *)calloc((size_t)cluster_size, sizeof(int));
    if (!counts || !displs)
    {
        free(counts);
        free(displs);
        return MPI_ERR_NO_MEM;
    }

    // 1. Learn how many height bytes each rank will send.
    int err = MPI_Gather(&local_bytes, 1, MPI_INT, counts, 1, MPI_INT, 0, MPI_COMM_WORLD);
    if (err != MPI_SUCCESS)
    {
        free(counts);
        free(displs);
        return err;
    }

    // 2. Place each rank's windows right after the previous rank's.
    size_t total_bytes = 0;
    for (int i = 0; i < cluster_size; i++)
    {
        displs[i] = (int)total_bytes;
        total_bytes += (size_t)counts[i];
    }

    uint8_t *all_heights = (uint8_t *)malloc(total_bytes > 0 ? total_bytes : 1);
    if (!all_heights)
    {
        free(counts);
        free(displs);
        return MPI_ERR_NO_MEM;
    }

    // 3. Receive every rank's heights in rank order.
    err = MPI_Gatherv(local_frames->heights, local_bytes, MPI_BYTE,
                      all_heights, counts, displs, MPI_BYTE,
                      0, MPI_COMM_WORLD);
    free(counts);
    free(displs);
    if (err != MPI_SUCCESS)
    {
        free(all_heights);
        return err;
    }

    out_all->heights = all_heights;
    out_all->num_windows = total_bytes / AUDIO_NUM_BANDS;
    return MPI_SUCCESS;
}

void run_master_node(int size)
{
    // 1. Load audio processor configuration and broadcast to workers
    AudioFormatConfig audio_cfg;
    if (load_audio_config(&audio_cfg) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to load audio configuration.");
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
    if (send_audio_config(&audio_cfg) != MPI_SUCCESS)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to broadcast audio configuration.");
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 2. Retrieve XOR key for decrypting the incoming audio workload
    const char *xor_key = getenv("AUDIO_XOR_KEY");
    if (xor_key == NULL || *xor_key == '\0')
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to retrieve XOR encryption key (AUDIO_XOR_KEY is not set).");
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
    size_t key_len = strlen(xor_key);

    // 3. Initialize the TCP server && accept incoming connection from client
    int server_fd, client_fd;
    server_fd = init_tcp_server(PORT);
    if (server_fd < 0)
    {
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    client_fd = accept_client_connection(server_fd);
    if (client_fd < 0)
    {
        close(server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 4. Read audio stream from client && fragment in chunks
    uint8_t *audio_buffer = NULL;
    uint64_t audio_file_size = 0;
    if (read_audio_stream(client_fd, (const uint8_t *)xor_key, key_len,
                          &audio_buffer, &audio_file_size) < 0)
    {
        close(client_fd);
        close(server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    int *sendcounts = NULL;
    int *displs = NULL;
    uint64_t *offsets = NULL;
    size_t bytes_per_sample = (size_t)(audio_cfg.bits_per_sample / 8) * (size_t)audio_cfg.channels;
    if (calculate_fragments_metadata(audio_file_size, size, bytes_per_sample, HEADER_SIZE,
                                     &sendcounts, &displs, &offsets) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to calculate fragments metadata.");
        free(audio_buffer);
        close(client_fd);
        close(server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 5. Distribute work among the workers
    uint8_t *my_chunk = NULL;
    int my_chunk_size = 0;
    uint64_t my_global_offset = 0;
    if (distribute_audio_work(audio_buffer, xor_key, key_len, sendcounts, displs, offsets,
                              &my_chunk, &my_chunk_size, &my_global_offset) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to distribute audio work.");
        free(sendcounts);
        free(displs);
        free(offsets);
        free(audio_buffer);
        close(client_fd);
        close(server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 6. Process local audio chunk
    AudioFrameResult local_results = {0};
    AudioWindowFrames local_frames = {0};
    if (process_local_audio_chunk(my_chunk, my_chunk_size, (const uint8_t *)xor_key, key_len,
                                  my_global_offset, &audio_cfg, &local_results, &local_frames) < 0)
    {
        free(my_chunk);
        free(sendcounts);
        free(displs);
        free(offsets);
        free(audio_buffer);
        close(client_fd);
        close(server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 7. Gather results from workers: one summary per node, then the heights of every window
    AudioFrameResult *all_results = NULL;
    AudioWindowFrames all_frames = {0};
    if (gather_audio_results(&local_results, size, &all_results) != MPI_SUCCESS ||
        gather_window_frames(&local_frames, size, &all_frames) != MPI_SUCCESS)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to collect results from cluster nodes.");
        free(my_chunk);
        free(sendcounts);
        free(displs);
        free(offsets);
        free(audio_buffer);
        close(client_fd);
        close(server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 11. Classify audio and calculate stats
    GlobalAudioStats global_stats;
    if (consolidate_audio_stats(all_results, size, &audio_cfg, &global_stats) == 0)
    {
        log_msg(LOG_LEVEL_INFO, "Master",
                "Summary | Class: %s | BPM: %.1f | RMS: %.4f | Centroid: %.1f Hz | "
                "Refresh: %.1f ms | Decay: %.2f",
                global_stats.label,
                global_stats.global_bpm,
                global_stats.weighted_overall_rms,
                global_stats.weighted_spectral_centroid_hz,
                global_stats.refresh_interval_ms,
                global_stats.decay_per_step);

        // 12. Real-time matrix playback loop
        led_matrix_display_stream(&audio_cfg, &global_stats, &all_frames);
    }

    // 10. Clean up resources
    free(all_frames.heights);
    free(local_frames.heights);
    free(all_results);
    free(my_chunk);
    free(sendcounts);
    free(displs);
    free(offsets);
    free(audio_buffer);
    close(client_fd);
    close(server_fd);
}
