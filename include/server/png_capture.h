// ==============================================
// PNG Capture Module Header
// ==============================================

#ifndef PNG_CAPTURE_H
#define PNG_CAPTURE_H

#include <stddef.h>
#include <stdint.h>

#include <lib/libaudio.h>

/**
 * @brief Writes the successfully displayed matrix frames as paginated PNG images.
 *
 * Each frame contains one target level (0..8) per matrix column. PNG files are
 * written under output_directory in playback order.
 *
 * @return 0 on success, or -1 on invalid input or an I/O/encoding error.
 */
int png_capture_write_frames(const uint8_t *frame_levels,
                             size_t frame_count,
                             const char *output_directory);

#endif
