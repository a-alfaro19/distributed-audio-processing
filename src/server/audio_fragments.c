// ==============================================
// Audio Payload Fragmentation Implementation
// ==============================================

#include <stdlib.h>
#include "audio_fragments.h"

int calculate_fragments_metadata(uint64_t total_size, int num_nodes,
                                 size_t bytes_per_sample, uint64_t first_offset,
                                 int **out_sendcounts, int **out_displs, uint64_t **out_offsets)
{
    if (num_nodes <= 0 || total_size == 0 || bytes_per_sample == 0)
    {
        return -1;
    }

    int *sendcounts = (int *)malloc(num_nodes * sizeof(int));
    int *displs = (int *)malloc(num_nodes * sizeof(int));
    uint64_t *offsets = (uint64_t *)malloc(num_nodes * sizeof(uint64_t));
    if (!sendcounts || !displs || !offsets)
    {
        free(sendcounts);
        free(displs);
        free(offsets);
        return -1;
    }

    // Split by whole samples; the last node takes the leftover samples and any trailing partial bytes.
    uint64_t base_chunk = (total_size / bytes_per_sample / (uint64_t)num_nodes) * bytes_per_sample;
    uint64_t remainder = total_size - base_chunk * (uint64_t)num_nodes;
    uint64_t current_offset = first_offset;
    for (int i = 0; i < num_nodes; i++)
    {
        sendcounts[i] = (int)(base_chunk + (i == num_nodes - 1 ? remainder : 0));
        displs[i] = (int)(current_offset - first_offset);
        offsets[i] = current_offset;
        current_offset += sendcounts[i];
    }

    *out_sendcounts = sendcounts;
    *out_displs = displs;
    *out_offsets = offsets;
    return 0;
}
