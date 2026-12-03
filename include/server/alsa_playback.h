// ==============================================
// ALSA WAV Playback Module
// ==============================================

#ifndef ALSA_PLAYBACK_H
#define ALSA_PLAYBACK_H

#include <time.h>
#include "wav_reconstruction.h"

/**
 * @brief Plays a WAV file.
 *
 * @param wav_path Path to the WAV file.
 * @param wav_info WAV format information.
 * @param start_time Optional monotonic start time; NULL starts playback immediately.
 * @return 0 on success, or -1 on failure.
 */
int alsa_playback_play_wav(const char *wav_path,
                           const WavPcmInfo *wav_info,
                           const struct timespec *start_time);

#endif /* ALSA_PLAYBACK_H */
