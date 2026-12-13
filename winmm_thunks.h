/*
 * winmm_thunks.h  -  Table type used by the generated winmm_thunks.c.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#ifndef WINMM_THUNKS_H
#define WINMM_THUNKS_H

/* Table of the forwarded winmm functions: export name + where to store the address in the real winmm.dll. */
typedef struct {
    const char *name;
    void **target;
} WinmmThunk;

extern const WinmmThunk winmm_thunk_table[];
extern const int winmm_thunk_count;

#endif
