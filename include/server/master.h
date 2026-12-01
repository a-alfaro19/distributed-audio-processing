// ==========================================
// Master Node Control Logic Header
// ==========================================

#ifndef MASTER_H
#define MASTER_H

/**
 * @brief Executes the main control flow for the Master node (rank 0).
 *
 * Loads configuration, initializes the TCP server, receives and distributes
 * the audio stream across cluster nodes, gathers processed results,
 * classifies the audio and computes global statistics, streams the results
 * in real time to the LED matrix, and cleans up resources.
 *
 * @param size Total number of MPI processes in the cluster.
 */
void run_master_node(int size);

#endif // MASTER_H
