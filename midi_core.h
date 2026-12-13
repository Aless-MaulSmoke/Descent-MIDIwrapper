/*
 * midi_core.h  -  Public interface of the portable core: platform hooks, MIDI input,
 *                 logging and breadcrumbs.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-06   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#ifndef MIDI_CORE_H
#define MIDI_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Platform hooks: the backend sets these BEFORE core_init(). */

/* Writes the name of the running DOS program (e.g. "descent") into out.
   Returns non-zero when a name was found. */
typedef int (*core_game_detector_fn)(char *out, size_t out_size);

void core_set_base_dir(const char *dir);            /* folder that contains music/ and the log */
void core_set_game_detector(core_game_detector_fn fn);

void core_init(void);
void core_shutdown(void);
void core_process_short_msg(uint32_t msg);
void core_reset(void);
/* The game asked to stop the music (All Notes/Sound Off, midiOutReset). Honours the per-track 'stop' flag. */
void core_game_stop(void);
void core_process_long_msg(const uint8_t *data, uint32_t length);

/* printf-style logger -> dosbox_midi.log (shared by all first-party modules). */
void core_log(const char *fmt, ...);

/* Breadcrumbs for crash/hang diagnosis: remembers the last operations in memory (readable by the crash logger)
   and writes them to the log as [TRACE] lines. A "enter" without its "leave" in the log shows where it hung. */
void core_trace(const char *what);
int  core_trace_get(int back, char *out, size_t cap);   /* back=0 is the newest; returns 0 when there is none */

#ifdef __cplusplus
}
#endif

#endif
