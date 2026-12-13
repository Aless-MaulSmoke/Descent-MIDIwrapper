/*
 * audio_player.h  -  Interface of the digital audio player.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#ifndef AUDIO_PLAYER_H
#define AUDIO_PLAYER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts playing an in-memory audio file (.ogg via stb_vorbis streaming; .mp3/.wav/.flac via miniaudio).
   Takes ownership of 'data' (must be malloc-compatible): it is freed on failure and when the track stops.
   Any track already playing is stopped first. Returns 1 on success. */
int  audio_play(void *data, size_t size, const char *name, int loop, float volume);
void audio_stop(void);
void audio_set_volume(float volume);   /* affects the current track only */
int  audio_is_playing(void);           /* 1 while a track is loaded and still sounding  */
void audio_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
