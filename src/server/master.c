// ==========================================
// Master Node Control Logic Implementation
// ==========================================

#define _POSIX_C_SOURCE 200809L

#include <mpi.h>
#include <limits.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <sys/socket.h>
#include <common/logger.h>
#include "master.h"
#include "socket_server.h"
#include "audio_config.h"
#include "audio_processor.h"
#include "audio_classifier.h"
#include "audio_fragments.h"
#include "led_matrix_display.h"
#include "wav_reconstruction.h"
#include "alsa_playback.h"
#include <common/byte_utils.h>
#include <crypto/cifrado.h>

#define PORT 8080
#define HEADER_SIZE 8

typedef struct
{
    const char *wav_path;
    const WavPcmInfo *wav_info;
    const struct timespec *start_time;
    int result;
} AudioPlaybackTask;

/**
 * @brief Runs blocking ALSA playback on a separate thread.
 *
 * @param argument Pointer to the playback task configuration.
 * @return NULL after playback finishes.
 */
static void *run_audio_playback(void *argument)
{
    AudioPlaybackTask *task = argument;
    task->result = alsa_playback_play_wav(task->wav_path, task->wav_info,
                                          task->start_time);
    return NULL;
}

/**
 * @brief Calculates a shared monotonic start timestamp one second ahead.
 *
 * @param out_start_time Receives the playback start timestamp.
 * @return 0 on success, or -1 if the monotonic clock cannot be read.
 */
static int get_synchronized_start_time(struct timespec *out_start_time)
{
    if (clock_gettime(CLOCK_MONOTONIC, out_start_time) < 0)
    {
        return -1;
    }
    out_start_time->tv_sec += 1;
    return 0;
}

/**
 * @brief Releases resources owned by the master audio-processing request.
 *
 * @param all_results Gathered results buffer, if allocated.
 * @param my_chunk Local encrypted audio chunk, if allocated.
 * @param sendcounts MPI chunk-size array, if allocated.
 * @param displs MPI buffer-displacement array, if allocated.
 * @param offsets Global XOR-offset array, if allocated.
 * @param audio_buffer Encrypted audio buffer, if allocated.
 * @param client_fd Client socket descriptor, or a negative value if unopened.
 * @param server_fd Server socket descriptor, or a negative value if unopened.
 */
static void cleanup_master_resources(AudioFrameResult *all_results,
                                     uint8_t *my_chunk,
                                     int *sendcounts,
                                     int *displs,
                                     uint64_t *offsets,
                                     uint8_t *audio_buffer,
                                     AudioWindowFrames *window_frames,
                                     int client_fd,
                                     int server_fd)
{
    free(all_results);
    free(my_chunk);
    free(sendcounts);
    free(displs);
    free(offsets);
    free(audio_buffer);
    if (window_frames)
    {
        free(window_frames->heights);
        window_frames->heights = NULL;
        window_frames->num_windows = 0;
    }

    if (client_fd >= 0 && close(client_fd) < 0)
    {
        log_errno(LOG_LEVEL_WARN, "Master", "Failed to close client socket");
    }
    if (server_fd >= 0 && close(server_fd) < 0)
    {
        log_errno(LOG_LEVEL_WARN, "Master", "Failed to close server socket");
    }
}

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
 * @brief Gathers per-window LED heights from all ranks in temporal rank order.
 *
 * The local rank's frame buffer is replaced with the combined buffer on success.
 *
 * @param frames Local frame data on entry and combined frame data on success.
 * @param cluster_size Number of ranks participating in the gather.
 * @return MPI_SUCCESS on success, or an MPI error code on failure.
 */
static int gather_window_frames(AudioWindowFrames *frames, int cluster_size)
{
    int rank = 0;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    if (rank != 0 || !frames || cluster_size <= 0 ||
        frames->num_windows > (size_t)INT_MAX / AUDIO_NUM_BANDS ||
        (frames->num_windows > 0 && !frames->heights))
    {
        return MPI_ERR_ARG;
    }

    int local_bytes = (int)(frames->num_windows * AUDIO_NUM_BANDS);
    int *receive_counts = calloc((size_t)cluster_size, sizeof(*receive_counts));
    int *displacements = calloc((size_t)cluster_size, sizeof(*displacements));
    if (!receive_counts || !displacements)
    {
        free(receive_counts);
        free(displacements);
        return MPI_ERR_NO_MEM;
    }

    int error = MPI_Gather(&local_bytes, 1, MPI_INT,
                           receive_counts, 1, MPI_INT,
                           0, MPI_COMM_WORLD);
    if (error != MPI_SUCCESS)
    {
        free(receive_counts);
        free(displacements);
        return error;
    }

    size_t total_bytes = 0;
    for (int process = 0; process < cluster_size; process++)
    {
        if (receive_counts[process] < 0 ||
            receive_counts[process] % AUDIO_NUM_BANDS != 0 ||
            total_bytes > (size_t)INT_MAX - (size_t)receive_counts[process])
        {
            free(receive_counts);
            free(displacements);
            return MPI_ERR_COUNT;
        }
        displacements[process] = (int)total_bytes;
        total_bytes += (size_t)receive_counts[process];
    }

    uint8_t *all_heights = total_bytes ? malloc(total_bytes) : NULL;
    if (total_bytes > 0 && !all_heights)
    {
        free(receive_counts);
        free(displacements);
        return MPI_ERR_NO_MEM;
    }

    error = MPI_Gatherv(frames->heights, local_bytes, MPI_BYTE,
                        all_heights, receive_counts, displacements, MPI_BYTE,
                        0, MPI_COMM_WORLD);
    free(receive_counts);
    free(displacements);
    if (error != MPI_SUCCESS)
    {
        free(all_heights);
        return error;
    }

    free(frames->heights);
    frames->heights = all_heights;
    frames->num_windows = total_bytes / AUDIO_NUM_BANDS;
    return MPI_SUCCESS;
}

/**
 * @brief Reconstructs the received WAV in the configured capture directory.
 *
 * @param encrypted_bytes Encrypted WAV bytes received from the client.
 * @param byte_count Number of bytes in @p encrypted_bytes.
 * @param key XOR key used by the client.
 * @param key_length Number of bytes in @p key.
 * @param wav_path Buffer that receives the generated WAV path.
 * @param wav_path_capacity Capacity of @p wav_path in bytes.
 * @param out_wav_info Receives the WAV PCM metadata.
 * @return 0 on success, or -1 on failure.
 */
static int reconstruct_received_wav(const uint8_t *encrypted_bytes,
                                    size_t byte_count,
                                    const uint8_t *key,
                                    size_t key_length,
                                    char *wav_path,
                                    size_t wav_path_capacity,
                                    WavPcmInfo *out_wav_info)
{
    // Read output directory from env
    const char *capture_directory = getenv("LED_MATRIX_CAPTURE_DIR");
    if (!capture_directory || capture_directory[0] == '\0')
    {
        capture_directory = "captures";
    }

    return wav_reconstruction_create(encrypted_bytes, byte_count,
                                     key, key_length, HEADER_SIZE,
                                     capture_directory, wav_path,
                                     wav_path_capacity, out_wav_info);
}

/**
 * @brief Plays a WAV file while displaying its results on the LED matrix.
 *
 * @param wav_path Path to the reconstructed WAV file.
 * @param wav_info Parsed WAV PCM information.
 * @param audio_cfg Audio processing configuration.
 * @param stats Consolidated audio statistics.
 * @param frames Chronological LED heights gathered from all ranks.
 * @return 0 on success, or -1 if audio playback fails.
 */
static int play_wav_with_matrix(const char *wav_path,
                                const WavPcmInfo *wav_info,
                                const AudioFormatConfig *audio_cfg,
                                const GlobalAudioStats *stats,
                                const AudioWindowFrames *frames)
{
    // 1. Calculate start time to synchronized audio play && matrix led display
    struct timespec synchronized_start;
    const struct timespec *start_time = NULL;
    if (get_synchronized_start_time(&synchronized_start) == 0)
    {
        start_time = &synchronized_start;
    }
    else
    {
        log_errno(LOG_LEVEL_WARN, "Master",
                  "Failed to schedule synchronized audio and matrix playback");
    }

    // 2. Start playback task
    AudioPlaybackTask playback_task = {
        .wav_path = wav_path,
        .wav_info = wav_info,
        .start_time = start_time,
        .result = -1};
    pthread_t playback_thread;
    int thread_error = pthread_create(&playback_thread, NULL,
                                      run_audio_playback,
                                      &playback_task);
    if (thread_error != 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master",
                "Failed to create ALSA playback thread: %s",
                strerror(thread_error));
        led_matrix_display_stream(audio_cfg, stats, frames, NULL);
        return -1;
    }

    // 3. Start display task
    led_matrix_display_stream(audio_cfg, stats, frames, start_time);

    // 4. Finish both tasks
    int join_error = pthread_join(playback_thread, NULL);
    if (join_error != 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master",
                "Failed to join ALSA playback thread: %s",
                strerror(join_error));
        return -1;
    }
    if (playback_task.result < 0)
    {
        log_msg(LOG_LEVEL_WARN, "Master",
                "ALSA playback failed; see AlsaPlayback log for details");
        return -1;
    }

    return 0;
}

void run_master_node(int size)
{
    int server_fd = -1;
    int client_fd = -1;
    uint8_t *audio_buffer = NULL;
    uint64_t audio_file_size = 0;
    int *sendcounts = NULL;
    int *displs = NULL;
    uint64_t *offsets = NULL;
    uint8_t *my_chunk = NULL;
    int my_chunk_size = 0;
    uint64_t my_global_offset = 0;
    AudioFrameResult *all_results = NULL;
    AudioWindowFrames window_frames = {0};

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
        log_msg(LOG_LEVEL_ERROR, "Master",
                "Failed to retrieve XOR encryption key (AUDIO_XOR_KEY is not set).");
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
    size_t key_len = strlen(xor_key);

    // 3. Initialize the TCP server && accept incoming connection from client
    server_fd = init_tcp_server(PORT);
    if (server_fd < 0)
    {
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    client_fd = accept_client_connection(server_fd);
    if (client_fd < 0)
    {
        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 4. Read audio stream from client && fragment in chunks
    if (read_audio_stream(client_fd, (const uint8_t *)xor_key, key_len,
                          &audio_buffer, &audio_file_size) < 0)
    {
        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    size_t bytes_per_sample =
        (size_t)(audio_cfg.bits_per_sample / 8) * (size_t)audio_cfg.channels;
    if (calculate_fragments_metadata(audio_file_size, size, bytes_per_sample,
                                     HEADER_SIZE, &sendcounts, &displs,
                                     &offsets) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to calculate fragments metadata.");

        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 5. Distribute work among the workers
    if (distribute_audio_work(audio_buffer, xor_key, key_len, sendcounts, displs, offsets,
                              &my_chunk, &my_chunk_size, &my_global_offset) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to distribute audio work.");

        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 6. Process local audio chunk
    AudioFrameResult local_results = {0};
    if (process_local_audio_chunk(my_chunk, my_chunk_size, (const uint8_t *)xor_key, key_len,
                                  my_global_offset, &audio_cfg, &local_results, &window_frames) < 0)
    {
        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 7. Gather results from workers
    if (gather_audio_results(&local_results, size, &all_results) != MPI_SUCCESS)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to collect results from cluster nodes.");

        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    if (gather_window_frames(&window_frames, size) != MPI_SUCCESS)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to collect per-window LED heights.");
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }

    // 8. Classify audio and calculate stats
    GlobalAudioStats global_stats;
    if (consolidate_audio_stats(all_results, size, &audio_cfg, &global_stats) < 0)
    {
        log_msg(LOG_LEVEL_ERROR, "Master", "Failed to consolidate audio statistics.");

        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        return;
    }

    // Print on terminal
    log_msg(LOG_LEVEL_INFO, "Master",
            "Summary | Class: %s | BPM: %.1f | RMS: %.4f | Centroid: %.1f Hz | "
            "Refresh: %.1f ms | Decay: %.2f",
            global_stats.label,
            global_stats.global_bpm,
            global_stats.weighted_overall_rms,
            global_stats.weighted_spectral_centroid_hz,
            global_stats.refresh_interval_ms,
            global_stats.decay_per_step);

    // 9. Reconstruct the received WAV
    char wav_path[512];
    WavPcmInfo wav_info;
    if (reconstruct_received_wav(audio_buffer, (size_t)audio_file_size,
                                 (const uint8_t *)xor_key, key_len,
                                 wav_path, sizeof(wav_path), &wav_info) < 0)
    {
        log_errno(LOG_LEVEL_ERROR, "Master",
                  "Failed to reconstruct received WAV; playing matrix without audio");

        // Show results on led matrix
        led_matrix_display_stream(&audio_cfg, &global_stats,
                                  &window_frames, NULL);

        // Cleanup resources
        cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                                 offsets, audio_buffer, &window_frames,
                                 client_fd, server_fd);
        return;
    }

    // 10. Play audio and matrix frames together.
    if (play_wav_with_matrix(wav_path, &wav_info, &audio_cfg,
                             &global_stats, &window_frames) < 0)
    {
        log_msg(LOG_LEVEL_WARN, "Master",
                "Audio and matrix playback did not complete successfully");
    }

    // 11. Cleanup resources.
    cleanup_master_resources(all_results, my_chunk, sendcounts, displs,
                             offsets, audio_buffer, &window_frames,
                             client_fd, server_fd);
}
