/*
 * version.h  -  Single source of the wrapper version (used by the code and by winmm.rc).
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-11
 * License: MIT (see the LICENSE file)
 */

/* To release a new version change the FOUR numbers and the two strings below together. */
#ifndef WRAPPER_VERSION_H
#define WRAPPER_VERSION_H

#define WRAPPER_VER_MAJOR 0
#define WRAPPER_VER_MINOR 1
#define WRAPPER_VER_PATCH 9
#define WRAPPER_VER_BUILD 0

#define WRAPPER_VERSION_NUM  WRAPPER_VER_MAJOR,WRAPPER_VER_MINOR,WRAPPER_VER_PATCH,WRAPPER_VER_BUILD
#define WRAPPER_VERSION_FILE "0.1.9.0"        /* FileVersion  (numbers above, dotted) */
#define WRAPPER_VERSION_STR  "0.1.9-alpha"    /* ProductVersion / what the log and the crash report show */

#define WRAPPER_PRODUCT_NAME "DOSBox Digital OST Wrapper"
#define WRAPPER_DESCRIPTION  "DOSBox Digital OST Wrapper - winmm.dll proxy that plays digital music instead of MIDI"
#define WRAPPER_AUTHOR       "Aless (MaulSmoke)"
#define WRAPPER_COPYRIGHT    "Copyright (C) 2026 Aless (MaulSmoke)"
#define WRAPPER_COMMENTS     "Alpha, Descent only. Credits: Aless (MaulSmoke) - project management and code review; Gemini - alpha version; Claude Code - final version. Uses miniaudio, miniz and stb_vorbis (public domain / MIT-0)."

#endif
