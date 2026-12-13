/*
 * backend_win32.c  -  Windows backend: winmm.dll proxy with a virtual MIDI device, active game
 *                     detection, a crash logger, and the hand-over of every other winmm call to the
 *                     real Windows winmm.dll.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-06   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#define WIN32_LEAN_AND_MEAN
#define _WINMM_
#include <windows.h>
#include <mmsystem.h>
#include <string.h>
#include "midi_core.h"
#include "winmm_thunks.h"
#include "version.h"




static HMODULE hOrigWinmm = NULL;
#define FAKE_MIDI_HANDLE ((HMIDIOUT)0x12345678)
typedef void (CALLBACK *MidiCallbackProc)(HMIDIOUT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
static DWORD_PTR g_midiCallback = 0;   /* callback given to midiOutOpen (event handle or function) */
static DWORD_PTR g_midiInstance = 0;
static DWORD     g_midiOpenFlags = 0;
static int g_thunkMissing = 0;   /* forwarded functions not found in the system winmm.dll */
static char g_baseDir[MAX_PATH] = ".";

/* Folder that contains this winmm.dll (= the DOSBox folder). music/ and the log live here. */
static void compute_base_dir(HINSTANCE hinst) {
    char *slash;
    if (!GetModuleFileNameA(hinst, g_baseDir, MAX_PATH)) {
        lstrcpyA(g_baseDir, ".");
        return;
    }
    slash = strrchr(g_baseDir, '\\');
    if (slash) *slash = 0; else lstrcpyA(g_baseDir, ".");
}

/* ---------- Active game detection ---------- */

typedef struct {
    DWORD pid;
    int   found;
    char  game[128];
} EnumCtx;

/* DOSBox 0.74 / DOSBox-X window title: "DOSBox 0.74-3, Cpu speed: ... Program:  DESCENT" */
static BOOL CALLBACK EnumTitleProc(HWND hwnd, LPARAM lp) {
    EnumCtx *c = (EnumCtx *)lp;
    DWORD pid = 0;
    char title[256];
    DWORD_PTR res = 0;
    const char *p;
    size_t n = 0;

    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != c->pid) return TRUE;

    title[0] = 0;
    if (!SendMessageTimeoutA(hwnd, WM_GETTEXT, sizeof(title), (LPARAM)title,
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &res)) return TRUE;

    p = strstr(title, "Program:");
    if (!p) return TRUE;
    p += 8;
    while (*p == ' ') p++;
    while (*p && *p != ' ' && *p != ',' && n + 1 < sizeof(c->game)) c->game[n++] = *p++;
    c->game[n] = 0;
    c->found = (n > 0);
    return !c->found;   /* FALSE stops the enumeration */
}

/* Fallback: first *.exe / *.com / *.bat argument on the DOSBox command line that is not DOSBox itself. */
static int DetectFromCmdLine(char *out, size_t size) {
    const char *p = GetCommandLineA();
    int first = 1;

    while (p && *p) {
        char tok[MAX_PATH];
        size_t n = 0;
        const char *dot, *base, *s1, *s2;

        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && n + 1 < sizeof(tok)) tok[n++] = *p++;
            if (*p == '"') p++;
        } else {
            while (*p && *p != ' ' && n + 1 < sizeof(tok)) tok[n++] = *p++;
        }
        tok[n] = 0;

        if (first) { first = 0; continue; }       /* argv[0] = DOSBox executable */
        if (tok[0] == '-' || tok[0] == 0) continue;

        dot = strrchr(tok, '.');
        if (!dot) continue;
        if (_stricmp(dot, ".exe") && _stricmp(dot, ".com") && _stricmp(dot, ".bat")) continue;

        s1 = strrchr(tok, '\\');
        s2 = strrchr(tok, '/');
        base = tok;
        if (s1 && s1 + 1 > base) base = s1 + 1;
        if (s2 && s2 + 1 > base) base = s2 + 1;
        if (_strnicmp(base, "dosbox", 6) == 0) continue;

        n = (size_t)(dot - base);
        if (n == 0 || n + 1 > size) continue;
        memcpy(out, base, n);
        out[n] = 0;
        return 1;
    }
    return 0;
}

static int DetectGame(char *out, size_t size) {
    EnumCtx c;
    ZeroMemory(&c, sizeof(c));
    c.pid = GetCurrentProcessId();
    EnumWindows(EnumTitleProc, (LPARAM)&c);
    if (c.found) {
        lstrcpynA(out, c.game, (int)size);
        return 1;
    }
    return DetectFromCmdLine(out, size);
}

/* ---------- Crash logger ----------
   Writes dosbox_crash.log next to winmm.dll when an unhandled exception happens, then lets Windows continue
   as usual. Uses only raw Win32 calls (no CRT, no heap) because the process may be in a damaged state. */
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = NULL;
static char g_crashPath[MAX_PATH + 32];

static void CrashWrite(HANDLE h, const char *s) {
    DWORD n;
    WriteFile(h, s, (DWORD)lstrlenA(s), &n, NULL);
}

static const char *CrashBaseName(const char *p) {
    const char *s = p;
    for (; *p; ++p) {
        if (*p == '\\' || *p == '/') s = p + 1;
    }
    return s;
}

static void CrashAddr(HANDLE h, const char *label, DWORD_PTR addr) {
    char line[MAX_PATH + 160];
    char mod[MAX_PATH];
    MEMORY_BASIC_INFORMATION mbi;

    mod[0] = 0;
    if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && mbi.AllocationBase &&
        GetModuleFileNameA((HMODULE)mbi.AllocationBase, mod, MAX_PATH)) {
        wsprintfA(line, "%s 0x%08X  %s+0x%X  (module base 0x%08X)\r\n", label, (DWORD)addr, CrashBaseName(mod),
                  (DWORD)(addr - (DWORD_PTR)mbi.AllocationBase), (DWORD)(DWORD_PTR)mbi.AllocationBase);
    } else {
        wsprintfA(line, "%s 0x%08X  (not inside a module)\r\n", label, (DWORD)addr);
    }
    CrashWrite(h, line);
}

static LONG WINAPI CrashFilter(EXCEPTION_POINTERS *ep) {
    static volatile LONG busy = 0;

    if (ep && InterlockedExchange(&busy, 1) == 0) {
        HANDLE h = CreateFileA(g_crashPath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            char line[256], crumb[96];
            SYSTEMTIME st;
            EXCEPTION_RECORD *er = ep->ExceptionRecord;
            int i;

            GetLocalTime(&st);
            wsprintfA(line, "==== CRASH %04d-%02d-%02d %02d:%02d:%02d  thread=%lu ====\r\n",
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentThreadId());
            CrashWrite(h, line);
            CrashWrite(h, "Wrapper: " WRAPPER_PRODUCT_NAME " v" WRAPPER_VERSION_STR "\r\n");
            wsprintfA(line, "Exception code 0x%08X, flags 0x%X\r\n", (DWORD)er->ExceptionCode, (DWORD)er->ExceptionFlags);
            CrashWrite(h, line);
            CrashAddr(h, "Fault address:", (DWORD_PTR)er->ExceptionAddress);
            if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
                wsprintfA(line, "Access violation: %s address 0x%08X\r\n",
                          er->ExceptionInformation[0] == 0 ? "reading" : (er->ExceptionInformation[0] == 1 ? "writing" : "executing"),
                          (DWORD)er->ExceptionInformation[1]);
                CrashWrite(h, line);
            }
#ifdef _M_IX86
            if (ep->ContextRecord) {
                const CONTEXT *c = ep->ContextRecord;
                wsprintfA(line, "EIP=%08X ESP=%08X EBP=%08X EAX=%08X EBX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X\r\n",
                          c->Eip, c->Esp, c->Ebp, c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi);
                CrashWrite(h, line);

                /* Poor man's stack trace: stack words that point into executable module code */
                CrashWrite(h, "Return-address candidates on the stack:\r\n");
                __try {
                    const DWORD *sp = (const DWORD *)c->Esp;
                    int found = 0;
                    for (i = 0; i < 512 && found < 40; ++i) {
                        MEMORY_BASIC_INFORMATION m;
                        DWORD v = sp[i];
                        if (VirtualQuery((LPCVOID)v, &m, sizeof(m)) && m.State == MEM_COMMIT && m.Type == MEM_IMAGE &&
                            (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) {
                            CrashAddr(h, "  ", (DWORD_PTR)v);
                            found++;
                        }
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    CrashWrite(h, "  (stack not readable)\r\n");
                }
            }
#endif
            CrashWrite(h, "Last wrapper operations (newest first):\r\n");
            for (i = 0; i < 16; ++i) {
                if (!core_trace_get(i, crumb, sizeof(crumb))) break;
                CrashWrite(h, "  ");
                CrashWrite(h, crumb);
                CrashWrite(h, "\r\n");
            }
            CrashWrite(h, "(see also the last [TRACE] lines of dosbox_midi.log)\r\n\r\n");
            CloseHandle(h);
        }
    }
    return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        char sysPath[MAX_PATH];
        GetSystemDirectoryA(sysPath, MAX_PATH);
        lstrcatA(sysPath, "\\winmm.dll");
        hOrigWinmm = LoadLibraryA(sysPath);
        {
            /* Point every forwarded export at the real winmm.dll of this Windows installation */
            int i, missing = 0;
            if (!hOrigWinmm) missing = winmm_thunk_count;
            for (i = 0; hOrigWinmm && i < winmm_thunk_count; ++i) {
                *winmm_thunk_table[i].target = (void *)GetProcAddress(hOrigWinmm, winmm_thunk_table[i].name);
                if (!*winmm_thunk_table[i].target) missing++;
            }
            g_thunkMissing = missing;
        }
        compute_base_dir(hinstDLL);
        lstrcpyA(g_crashPath, g_baseDir);
        lstrcatA(g_crashPath, "\\dosbox_crash.log");
        g_prevFilter = SetUnhandledExceptionFilter(CrashFilter);
        core_set_base_dir(g_baseDir);
        core_set_game_detector(DetectGame);
        core_init();
        core_log("[CORE] Crash logger installed (writes dosbox_crash.log)");
        if (g_thunkMissing) core_log("[CORE] WARNING: %d winmm function(s) could not be resolved from the system winmm.dll", g_thunkMissing);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        /* lpvReserved != NULL: process is terminating. Do not touch audio threads under the loader lock. */
        if (lpvReserved == NULL) {
            SetUnhandledExceptionFilter(g_prevFilter);
            core_shutdown();
            if (hOrigWinmm) FreeLibrary(hOrigWinmm);
        }
    }
    return TRUE;
}

MMRESULT WINAPI midiOutOpen(LPHMIDIOUT phmo, UINT uDeviceID, DWORD_PTR dwCallback, DWORD_PTR dwInstance, DWORD fdwOpen) {
    (void)uDeviceID;
    g_midiCallback = dwCallback;
    g_midiInstance = dwInstance;
    g_midiOpenFlags = fdwOpen;
    if (phmo) *phmo = FAKE_MIDI_HANDLE;
    core_reset();
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutClose(HMIDIOUT hmo) {
    core_reset();
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutShortMsg(HMIDIOUT hmo, DWORD dwMsg) {
    core_process_short_msg((uint32_t)dwMsg);
    return MMSYSERR_NOERROR;
}

/* A real device reports "buffer played" through the callback given to midiOutOpen. DOSBox waits for that
   event before the next SysEx, so a fake device must signal it or the emulator stalls for 2 seconds. */
static void MidiSignalDone(LPMIDIHDR pmh) {
    switch (g_midiOpenFlags & CALLBACK_TYPEMASK) {
    case CALLBACK_EVENT:
        if (g_midiCallback) SetEvent((HANDLE)g_midiCallback);
        break;
    case CALLBACK_FUNCTION:
        if (g_midiCallback) ((MidiCallbackProc)g_midiCallback)(FAKE_MIDI_HANDLE, MOM_DONE, g_midiInstance, (DWORD_PTR)pmh, 0);
        break;
    default:
        break;
    }
}

MMRESULT WINAPI midiOutLongMsg(HMIDIOUT hmo, LPMIDIHDR pmh, UINT cbmh) {
    (void)hmo; (void)cbmh;
    if (!pmh) return MMSYSERR_INVALPARAM;
    if (pmh->lpData && pmh->dwBytesRecorded > 0) {
        core_process_long_msg((const uint8_t *)pmh->lpData, (uint32_t)pmh->dwBytesRecorded);
    } else if (pmh->lpData && pmh->dwBufferLength > 0) {
        core_process_long_msg((const uint8_t *)pmh->lpData, (uint32_t)pmh->dwBufferLength);
    }
    pmh->dwFlags |= MHDR_DONE;
    pmh->dwFlags &= ~MHDR_INQUEUE;
    MidiSignalDone(pmh);
    return MMSYSERR_NOERROR;
}

/* These four used to be forwarded to the real winmm.dll WITH OUR FAKE HANDLE, which Windows may dereference.
   They are answered here instead. */
MMRESULT WINAPI midiOutPrepareHeader(HMIDIOUT hmo, LPMIDIHDR pmh, UINT cbmh) {
    (void)hmo;
    if (!pmh || cbmh < sizeof(MIDIHDR)) return MMSYSERR_INVALPARAM;
    pmh->dwFlags |= MHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutUnprepareHeader(HMIDIOUT hmo, LPMIDIHDR pmh, UINT cbmh) {
    (void)hmo;
    if (!pmh || cbmh < sizeof(MIDIHDR)) return MMSYSERR_INVALPARAM;
    if (pmh->dwFlags & MHDR_INQUEUE) return MIDIERR_STILLPLAYING;
    pmh->dwFlags &= ~MHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutGetVolume(HMIDIOUT hmo, LPDWORD pdwVolume) {
    (void)hmo;
    if (pdwVolume) *pdwVolume = 0xFFFFFFFF;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutSetVolume(HMIDIOUT hmo, DWORD dwVolume) {
    (void)hmo; (void)dwVolume;
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutReset(HMIDIOUT hmo) {
    core_game_stop();
    return MMSYSERR_NOERROR;
}

UINT WINAPI midiOutGetNumDevs(void) {
    return 1;
}

MMRESULT WINAPI midiOutGetDevCapsA(UINT_PTR uDeviceID, LPMIDIOUTCAPSA pmoc, UINT cbmoc) {
    if (pmoc && cbmoc >= sizeof(MIDIOUTCAPSA)) {
        ZeroMemory(pmoc, sizeof(MIDIOUTCAPSA));
        pmoc->wMid = 1;
        pmoc->wPid = 1;
        pmoc->vDriverVersion = 0x0100;
        lstrcpyA(pmoc->szPname, "Descent Digital MIDI Wrapper");
        pmoc->wTechnology = MOD_MIDIPORT;
        pmoc->wVoices = 16;
        pmoc->wNotes = 16;
        pmoc->wChannelMask = 0xFFFF;
        pmoc->dwSupport = MIDICAPS_VOLUME;
    }
    return MMSYSERR_NOERROR;
}

MMRESULT WINAPI midiOutGetDevCapsW(UINT_PTR uDeviceID, LPMIDIOUTCAPSW pmoc, UINT cbmoc) {
    if (pmoc && cbmoc >= sizeof(MIDIOUTCAPSW)) {
        ZeroMemory(pmoc, sizeof(MIDIOUTCAPSW));
        pmoc->wMid = 1;
        pmoc->wPid = 1;
        pmoc->vDriverVersion = 0x0100;
        lstrcpyW(pmoc->szPname, L"Descent Digital MIDI Wrapper");
        pmoc->wTechnology = MOD_MIDIPORT;
        pmoc->wVoices = 16;
        pmoc->wNotes = 16;
        pmoc->wChannelMask = 0xFFFF;
        pmoc->dwSupport = MIDICAPS_VOLUME;
    }
    return MMSYSERR_NOERROR;
}

