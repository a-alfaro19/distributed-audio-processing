// ==============================================
// Audio Payload Fragmentation Header
// ==============================================

#ifndef AUDIO_FRAGMENTS_H
#define AUDIO_FRAGMENTS_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Splits the audio payload into one contiguous chunk per node.
 *
 * Every chunk except the last holds a whole number of samples, so no node
 * starts reading in the middle of a sample. The last chunk absorbs the
 * remaining bytes.
 *
 * @param total_size Total size of the audio payload in bytes.
 * @param num_nodes Number of MPI processes receiving a chunk.
 * @param bytes_per_sample Bytes per sample frame (bits / 8 * channels).
 * @param first_offset Position of the first payload byte in the XOR stream.
 * @param out_sendcounts Receives the allocated array of chunk sizes.
 * @param out_displs Receives the allocated array of buffer displacements.
 * @param out_offsets Receives the allocated array of XOR stream offsets.
 * @return int 0 on success, or -1 on invalid arguments or allocation failure.
 */
int calculate_fragments_metadata(uint64_t total_size, int num_nodes,
                                 size_t bytes_per_sample, uint64_t first_offset,
                                 int **out_sendcounts, int **out_displs, uint64_t **out_offsets);

#endif /* AUDIO_FRAGMENTS_H */
