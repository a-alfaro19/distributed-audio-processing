// ==============================================
// PNG Capture Module Implementation
// ==============================================

#define _POSIX_C_SOURCE 200809L /* Enables POSIX.1-2008 interfaces used below. */

#include "png_capture.h"

#include <errno.h>
#include <fcntl.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <common/logger.h>

#define PNG_TILE_COLUMNS 8 // Matrix-frame tiles arranged horizontally on each PNG page.
#define PNG_TILE_ROWS 32 // Matrix-frame tiles arranged vertically on each PNG page.
#define PNG_FRAMES_PER_PAGE (PNG_TILE_COLUMNS * PNG_TILE_ROWS) // Maximum frames stored per page.
#define PNG_LED_SCALE 8 // Pixel scale for each individual LED cell.
#define PNG_FRAME_SIZE (AUDIO_MATRIX_COLS * PNG_LED_SCALE) // Width and height of one frame tile.
#define PNG_FRAME_GUTTER 6 // Pixel spacing between adjacent frame tiles.
#define PNG_IMAGE_WIDTH \
    (PNG_TILE_COLUMNS * PNG_FRAME_SIZE + (PNG_TILE_COLUMNS - 1) * PNG_FRAME_GUTTER) /* Total page width in pixels. */
#define PNG_IMAGE_HEIGHT \
    (PNG_TILE_ROWS * PNG_FRAME_SIZE + (PNG_TILE_ROWS - 1) * PNG_FRAME_GUTTER) /* Total page height in pixels. */
#define PNG_CHANNELS 3 // Number of color components in each RGB pixel.

/**
 * @brief Fills a rectangular region of the RGB image buffer with one color.
 *
 * @param pixels Destination buffer for the full PNG image.
 * @param x Left coordinate of the rectangle.
 * @param y Top coordinate of the rectangle.
 * @param width Rectangle width in pixels.
 * @param height Rectangle height in pixels.
 * @param color RGB color applied to each pixel.
 */
static void fill_rect(png_bytep pixels, size_t x, size_t y,
                      size_t width, size_t height,
                      const png_byte color[PNG_CHANNELS])
{
    for (size_t row = y; row < y + height; row++)
    {
        for (size_t column = x; column < x + width; column++)
        {
            size_t offset = (row * PNG_IMAGE_WIDTH + column) * PNG_CHANNELS;
            memcpy(&pixels[offset], color, PNG_CHANNELS);
        }
    }
}

/**
 * @brief Creates the output directory if needed and verifies it is a directory.
 *
 * @param output_directory Path to the PNG output directory.
 * @return int 0 if the directory exists or was created, or -1 on error.
 */
static int ensure_output_directory(const char *output_directory)
{
    if (mkdir(output_directory, 0755) == 0 || errno == EEXIST)
    {
        struct stat directory_stat;
        if (stat(output_directory, &directory_stat) < 0)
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
 * @brief Renders and writes one page of matrix frames as an RGB PNG.
 *
 * Frames are placed in row-major order. Each frame consists of
 * AUDIO_MATRIX_COLS consecutive column levels in the range [0, AUDIO_MATRIX_ROWS].
 *
 * @param path Destination path for the PNG file; it must not already exist.
 * @param frame_levels Flat array of column levels for all captured frames.
 * @param page_frame_count Number of frames to render on this page.
 * @param first_frame Zero-based index of the first frame in @p frame_levels.
 * @param page_number One-based page number stored in the PNG description.
 * @return int 0 on success, or -1 on allocation, file, or PNG encoding failure.
 */
static int write_png_page(const char *path,
                          const uint8_t *frame_levels,
                          size_t page_frame_count,
                          size_t first_frame,
                          size_t page_number)
{
    static const png_byte background[PNG_CHANNELS] = {8, 12, 17};
    static const png_byte led_off[PNG_CHANNELS] = {31, 42, 49};
    static const png_byte led_on[PNG_CHANNELS] = {44, 226, 132};

    const size_t row_bytes = PNG_IMAGE_WIDTH * PNG_CHANNELS;
    const size_t image_bytes = row_bytes * PNG_IMAGE_HEIGHT;

    // 1. Allocate the RGB canvas and paint its background, including the page gutters.
    png_bytep pixels = malloc(image_bytes);
    if (!pixels)
    {
        return -1;
    }

    for (size_t i = 0; i < image_bytes; i += PNG_CHANNELS)
    {
        memcpy(&pixels[i], background, PNG_CHANNELS);
    }

    // 2. Place each frame in row-major order and draw column levels upward from the bottom.
    for (size_t frame_index = 0; frame_index < page_frame_count; frame_index++)
    {
        size_t tile_x = frame_index % PNG_TILE_COLUMNS;
        size_t tile_y = frame_index / PNG_TILE_COLUMNS;
        size_t origin_x = tile_x * (PNG_FRAME_SIZE + PNG_FRAME_GUTTER);
        size_t origin_y = tile_y * (PNG_FRAME_SIZE + PNG_FRAME_GUTTER);
        size_t frame_offset = (first_frame + frame_index) * AUDIO_MATRIX_COLS;
        const uint8_t *levels = &frame_levels[frame_offset];

        for (size_t column = 0; column < AUDIO_MATRIX_COLS; column++)
        {
            size_t height = levels[column];
            if (height > AUDIO_MATRIX_ROWS)
            {
                height = AUDIO_MATRIX_ROWS;
            }

            for (size_t row = 0; row < AUDIO_MATRIX_ROWS; row++)
            {
                const png_byte *color = (row >= AUDIO_MATRIX_ROWS - height) ? led_on : led_off;
                fill_rect(pixels,
                          origin_x + column * PNG_LED_SCALE + 1,
                          origin_y + row * PNG_LED_SCALE + 1,
                          PNG_LED_SCALE - 2,
                          PNG_LED_SCALE - 2,
                          color);
            }
        }
    }

    // 3. Create a new file without overwriting existing evidence, then initialize libpng.
    int file_descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (file_descriptor < 0)
    {
        free(pixels);
        return -1;
    }
    FILE *file = fdopen(file_descriptor, "wb");
    if (!file)
    {
        int saved_errno = errno;
        close(file_descriptor);
        unlink(path);
        free(pixels);
        errno = saved_errno;
        return -1;
    }

    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png)
    {
        int saved_errno = ENOMEM;
        fclose(file);
        unlink(path);
        free(pixels);
        errno = saved_errno;
        return -1;
    }

    png_infop info = png_create_info_struct(png);
    if (!info)
    {
        png_destroy_write_struct(&png, NULL);
        fclose(file);
        unlink(path);
        free(pixels);
        errno = ENOMEM;
        return -1;
    }

    if (setjmp(png_jmpbuf(png)))
    {
        png_destroy_write_struct(&png, &info);
        fclose(file);
        unlink(path);
        free(pixels);
        errno = EIO;
        return -1;
    }

    // 4. Describe the RGB image and embed the frame range represented by this page.
    png_init_io(png, file);
    png_set_IHDR(png, info, PNG_IMAGE_WIDTH, PNG_IMAGE_HEIGHT, 8,
                 PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);

    char description[128];
    size_t last_frame = first_frame + page_frame_count;
    snprintf(description, sizeof(description),
             "Successful matrix frames %zu-%zu (page %zu)",
             first_frame + 1, last_frame, page_number);
    png_text text = {
        .compression = PNG_TEXT_COMPRESSION_NONE,
        .key = "Description",
        .text = description};
    png_set_text(png, info, &text, 1);
    png_write_info(png, info);

    // 5. Encode the canvas one scanline at a time and finish the PNG stream.
    for (size_t row = 0; row < PNG_IMAGE_HEIGHT; row++)
    {
        png_write_row(png, &pixels[row * row_bytes]);
    }
    png_write_end(png, info);

    png_destroy_write_struct(&png, &info);
    free(pixels);

    if (fclose(file) != 0)
    {
        int saved_errno = errno;
        unlink(path);
        errno = saved_errno;
        return -1;
    }

    return 0;
}

int png_capture_write_frames(const uint8_t *frame_levels,
                             size_t frame_count,
                             const char *output_directory)
{
    if (!frame_levels || frame_count == 0 ||
        !output_directory || output_directory[0] == '\0')
    {
        errno = EINVAL;
        return -1;
    }
    if (frame_count > SIZE_MAX / AUDIO_MATRIX_COLS)
    {
        errno = EOVERFLOW;
        return -1;
    }

    // 1. Prepare the destination and a shared run identifier for all generated pages.
    if (ensure_output_directory(output_directory) < 0)
    {
        return -1;
    }

    struct timespec now;
    struct tm local_time;
    if (clock_gettime(CLOCK_REALTIME, &now) < 0)
    {
        return -1;
    }
    if (localtime_r(&now.tv_sec, &local_time) == NULL)
    {
        errno = EOVERFLOW;
        return -1;
    }

    char timestamp[32];
    if (strftime(timestamp, sizeof(timestamp), "%Y%m%d_%H%M%S", &local_time) == 0)
    {
        errno = EOVERFLOW;
        return -1;
    }

    // 2. Split the chronological frame sequence into fixed-size PNG pages.
    size_t page_count = ((frame_count - 1) / PNG_FRAMES_PER_PAGE) + 1;
    for (size_t page = 0; page < page_count; page++)
    {
        // 3. Name each page uniquely, render its frame range, and report the saved evidence.
        char path[512];
        int path_length = snprintf(path, sizeof(path),
                                  "%s/led_matrix_%s_%09ld_pid%ld_page_%03zu.png",
                                  output_directory, timestamp,
                                  now.tv_nsec, (long)getpid(), page + 1);
        if (path_length < 0 || (size_t)path_length >= sizeof(path))
        {
            errno = ENAMETOOLONG;
            return -1;
        }

        size_t first_frame = page * PNG_FRAMES_PER_PAGE;
        size_t remaining_frames = frame_count - first_frame;
        size_t page_frame_count = (remaining_frames < PNG_FRAMES_PER_PAGE)
                                      ? remaining_frames
                                      : PNG_FRAMES_PER_PAGE;
        if (write_png_page(path, frame_levels, page_frame_count, first_frame, page + 1) < 0)
        {
            return -1;
        }

        log_msg(LOG_LEVEL_INFO, "PngCapture", "Saved LED matrix evidence to %s", path);
    }

    return 0;
}
