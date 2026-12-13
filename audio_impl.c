/*
 * audio_impl.c  -  Single translation unit that compiles the miniaudio and stb_vorbis
 *                  implementations. Build flags: see make.bat.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#define MINIAUDIO_IMPLEMENTATION
#include "third_party/miniaudio.h"

/* stb_vorbis implementation must come after miniaudio's. */
#include "third_party/stb_vorbis.c"
