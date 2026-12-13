/*
 * midi_core.c  -  Portable core: recognizes songs from the MIDI stream and drives playback.
 *                 Fingerprints the first 24 note/program events (FNV-1a), supports early
 *                 identification (0xHASH@N), applies the per-track loop/volume/stop/vol flags of
 *                 tracks.ini, follows the game's volume slider, and writes dosbox_midi.log.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-06   Last modified: 2026-12-11
 * License: MIT (see the LICENSE file)
 */

#define _CRT_SECURE_NO_WARNINGS
#include "midi_core.h"
#include "ost_pack.h"
#include "audio_player.h"
#include "version.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FNV_OFFSET_BASIS 2166136261u
#define FNV_PRIME 16777619u
#define CAPTURE_LIMIT 24

static uint32_t current_hash = FNV_OFFSET_BASIS;
static int captured_events = 0;

static char base_dir[512] = ".";
static core_game_detector_fn game_detector = NULL;

static FILE *log_file = NULL;
static int log_started = 0;

/* Volume = the highest CC7 of the last BURST of Channel Volume messages, where a burst is a run of CC7 on
   distinct channels (a repeated channel starts a new burst). The master only changes once a burst covers at
   least VOLUME_BURST_MIN_CHANNELS channels: the in-game slider re-sends many channels at once (7 to 9 seen),
   whereas the music itself automates volume on a few instruments (game02: channels 1, 7 and 14, every ~58 ms)
   and those must not move the master volume. 0.1.3: raised from 3 to 7 for that reason.
   0.1.4: when the game stops a song it zeroes CC7 on 7+ channels; with the higher threshold the next song no
   longer restored the master, so it started silent. A burst whose highest value is 0 is now ignored while no
   song is identified (after a stop, before the next match). A slider set to 0 during a song still applies.
   0.1.8: that now covers EVERY burst while no song is identified, not only zeroes: the song's own start volumes
   (game03: highest 0.35, game12: 0.40) arrived before the match and were taken as the slider.
   Tracks marked vol=0 in tracks.ini ignore these changes while they play (e.g. the escape sequence, which
   the game fades out through CC7 on several channels). */
#define VOLUME_BURST_MIN_CHANNELS 7
static uint16_t volume_burst_mask = 0;
static int      volume_burst_max = 0;
static int      volume_master = 127;      /* 0..127, persists across tracks */
static int      volume_ignored_logged = 0;
static int      volume_lock_logged = 0;
static float    track_volume = 1.0f;      /* volume from tracks.ini of the current track */
static int      track_obey_stop = 1;      /* 'stop' flag of the track that is playing */
static int      track_follow_volume = 1;  /* 'vol' flag of the track that is playing */

/* Diagnostics */
#define VOLUME_LOG_LIMIT 1000
static int volume_log_count = 0;
static uint8_t seen_cc[128];

static double t_first_ms = 0.0;   /* first note/program event of the current song */

/* Wall-clock milliseconds (clock() is wall time on MSVC; Phase 4 backends can provide a better source). */
static double now_ms(void) {
    return (double)clock() * 1000.0 / (double)CLOCKS_PER_SEC;
}
static double log_t0 = 0.0;
static int audio_disabled = 0;    /* no_audio.flag present: MIDI is intercepted and logged but nothing is played */

static ost_pack *pack = NULL;
static int pack_attempted = 0;
static char pack_game[64] = "";
static const ost_track *started_track = NULL;   /* track started for the current song (NULL = none yet) */
static char last_played[260] = "";                  /* path of the digital track started last (for the same-track rule) */

/* ------------------------------------------------------------------ */
/* Logging (file is recreated once per session: first open uses "w")   */
/* ------------------------------------------------------------------ */
void core_log(const char *fmt, ...) {
    va_list ap;
    if (!log_file) {
        char path[640];
        const char *mode = log_started ? "a" : "w";
        snprintf(path, sizeof(path), "%s/dosbox_midi.log", base_dir);
        log_file = fopen(path, mode);
        if (!log_file) log_file = fopen("dosbox_midi.log", mode);
        if (!log_file) return;
        log_started = 1;
        log_t0 = now_ms();
    }
    fprintf(log_file, "[%8.3f] ", (now_ms() - log_t0) / 1000.0);   /* seconds since the log was opened */
    va_start(ap, fmt);
    vfprintf(log_file, fmt, ap);
    va_end(ap);
    fputc('\n', log_file);
    fflush(log_file);
}

#define TRACE_RING 16
#define TRACE_LEN 72
static char trace_ring[TRACE_RING][TRACE_LEN];
static long trace_count = 0;

void core_trace(const char *what) {
    snprintf(trace_ring[trace_count % TRACE_RING], TRACE_LEN, "%s", what ? what : "?");
    trace_count++;
    core_log("[TRACE] %s", what ? what : "?");
}

int core_trace_get(int back, char *out, size_t cap) {
    long idx;
    if (!out || cap == 0 || back < 0 || back >= TRACE_RING || back >= trace_count) return 0;
    idx = (trace_count - 1 - back) % TRACE_RING;
    snprintf(out, cap, "%s", trace_ring[idx]);
    return 1;
}

void core_set_base_dir(const char *dir) {
    if (dir && dir[0]) snprintf(base_dir, sizeof(base_dir), "%s", dir);
}

void core_set_game_detector(core_game_detector_fn fn) {
    game_detector = fn;
}

static float master_volume(void) {
    return (float)volume_master / 127.0f;
}

/* ------------------------------------------------------------------ */
/* Game / pack selection                                               */
/* ------------------------------------------------------------------ */
static void sanitize_game(const char *in, char *out, size_t cap) {
    size_t n = 0;
    for (; *in && n + 1 < cap; ++in) {
        unsigned char c = (unsigned char)*in;
        if (isalnum(c)) out[n++] = (char)tolower(c);
        else if (c == '_' || c == '-') out[n++] = (char)c;
    }
    out[n] = 0;
}

static void refresh_pack_impl(void) {
    char raw[128] = "";
    char game[64];

    if (game_detector && !game_detector(raw, sizeof(raw))) raw[0] = 0;
    sanitize_game(raw, game, sizeof(game));

    if (!game[0] && pack) return;                                   /* detection glitch: keep what we have */
    if (pack_attempted && strcmp(game, pack_game) == 0) return;     /* same game as before */

    started_track = NULL;
    last_played[0] = 0;
    if (pack) { ost_close(pack); pack = NULL; }
    snprintf(pack_game, sizeof(pack_game), "%s", game);
    pack_attempted = 1;
    core_log("[GAME] Detected program: '%s'", game[0] ? game : "(unknown)");
    pack = ost_open(base_dir, game);
}

static void refresh_pack(void) {
    core_trace("refresh_pack: enter (game detection)");
    refresh_pack_impl();
    core_trace("refresh_pack: leave");
}

/* Reads and plays the track of entry t; 'events' is how many fingerprint events identified it. */
static void start_track(const ost_track *t, int events) {
    void *data;
    size_t size = 0;
    double t0 = now_ms(), t1, t2;

    if (audio_disabled) {
        core_log("[OST] Audio disabled (no_audio.flag): would play '%s' after %d events", t->path, events);
        started_track = t;
        return;
    }
    /* Same-track rule: the game restarts a MIDI that ends before the digital track does (e.g. map 04). If the
       track that is already playing is the one just identified, leave it alone instead of restarting it. */
    if (audio_is_playing() && last_played[0] && strcmp(last_played, t->path) == 0) {
        started_track = t;
        core_log("[OST] '%s' is already playing: not restarted (%d events)", t->path, events);
        return;
    }
    core_trace("start_track: reading the track file");
    data = ost_read(pack, t->path, &size);
    t1 = now_ms();
    if (!data) {
        core_log("[OST] Could not read '%s'", t->path);
        return;
    }
    track_volume = t->volume;
    if (!audio_play(data, size, t->path, t->loop, track_volume * master_volume())) return;
    t2 = now_ms();
    core_trace("start_track: leave");

    started_track = t;
    snprintf(last_played, sizeof(last_played), "%s", t->path);
    track_obey_stop = t->obey_stop;
    track_follow_volume = t->follow_volume;
    volume_lock_logged = 0;
    core_log("[TIMING] started '%s' with %d events: %.0f ms after the first event (read=%.0f ms, start audio=%.0f ms)",
             t->path, events, t2 - t_first_ms, t1 - t0, t2 - t1);
    if (!t->obey_stop) core_log("[OST] Track ignores the game's stop signal (stop=0)");
    if (!t->follow_volume) core_log("[OST] Track ignores the game's volume changes (vol=0)");
}

/* Called when the full 24-event fingerprint is complete. */
static void finish_fingerprint(uint8_t status, uint8_t data1) {
    const ost_track *t = pack ? ost_find(pack, current_hash, CAPTURE_LIMIT) : NULL;

    if (started_track) {
        core_log("[HASH24] Full fingerprint: 0x%08X (24th event: 0x%02X 0x%02X)", current_hash, status, data1);
    } else {
        core_log("[TRACK DETECTED] Hash: 0x%08X (24th event: 0x%02X 0x%02X)", current_hash, status, data1);
        core_log("[TIMING] detection: %.0f ms after the first note/program event", now_ms() - t_first_ms);
    }
    if (!pack) return;

    if (!started_track) {
        if (t) start_track(t, CAPTURE_LIMIT);
        else core_log("[OST] No mapping for hash 0x%08X", current_hash);
    } else if (t && strcmp(t->path, started_track->path) != 0) {
        /* An early (short-fingerprint) match disagrees with the full fingerprint: trust the full one. */
        core_log("[OST] Early match '%s' corrected to '%s' by the full fingerprint", started_track->path, t->path);
        start_track(t, CAPTURE_LIMIT);
    }
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */
void core_init(void) {
    current_hash = FNV_OFFSET_BASIS;
    captured_events = 0;
    started_track = NULL;
    volume_burst_mask = 0;
    volume_burst_max = 0;
    volume_master = 127;
    volume_ignored_logged = 0;
    volume_lock_logged = 0;
    memset(seen_cc, 0, sizeof(seen_cc));
    volume_log_count = 0;
    core_log("=== [CORE] MIDI Engine Initialized ===");
    core_log("[CORE] %s v%s", WRAPPER_PRODUCT_NAME, WRAPPER_VERSION_STR);
    core_log("[CORE] Base dir: %s", base_dir);
    core_log("[CORE] Build: %s %s", __DATE__, __TIME__);
    {
        char path[640];
        FILE *f;
        snprintf(path, sizeof(path), "%s/no_audio.flag", base_dir);
        f = fopen(path, "rb");
        audio_disabled = (f != NULL);
        if (f) {
            fclose(f);
            core_log("[CORE] no_audio.flag found: digital audio is DISABLED (MIDI is only intercepted and logged)");
        }
    }
}

void core_shutdown(void) {
    audio_shutdown();
    started_track = NULL;
    last_played[0] = 0;
    if (pack) { ost_close(pack); pack = NULL; }
    pack_attempted = 0;
    pack_game[0] = 0;
    core_log("=== [CORE] MIDI Engine Shutdown ===");
    if (log_file) {
        fclose(log_file);
        log_file = NULL;
    }
}

static void reset_fingerprint(void) {
    current_hash = FNV_OFFSET_BASIS;
    captured_events = 0;
    started_track = NULL;
}

/* Hard reset (device opened/closed): always stops the music. */
void core_reset(void) {
    reset_fingerprint();
    track_obey_stop = 1;
    track_follow_volume = 1;
    audio_stop();
    core_log("[CORE] Stream Reset / New Track Ready");
}

/* The game says "stop the music". The fingerprint is always reset so the next song can be identified, but the
   digital track keeps playing if tracks.ini marked it stop=0. A new detected song replaces it anyway. */
void core_game_stop(void) {
    reset_fingerprint();
    if (audio_is_playing() && !track_obey_stop) {
        core_log("[CORE] Game stop signal ignored (stop=0): track plays to its end");
        return;
    }
    track_obey_stop = 1;
    track_follow_volume = 1;
    audio_stop();
    core_log("[CORE] Stream Reset / New Track Ready");
}

/* ------------------------------------------------------------------ */
/* MIDI stream                                                         */
/* ------------------------------------------------------------------ */
void core_process_short_msg(uint32_t msg) {
    uint8_t status = msg & 0xFF;
    uint8_t data1  = (msg >> 8) & 0xFF;
    uint8_t data2  = (msg >> 16) & 0xFF;
    uint8_t cmd    = status & 0xF0;

    /* Channel Volume (CC7): the in-game music slider scales the digital track */
    if (cmd == 0xB0 && data1 == 0x07) {
        uint16_t bit = (uint16_t)(1u << (status & 0x0F));
        int channels, prev_master = volume_master, v = data2 & 0x7F;
        uint16_t t;

        if (volume_burst_mask & bit) {              /* channel repeated: a new burst starts */
            volume_burst_mask = 0;
            volume_burst_max = 0;
        }
        volume_burst_mask |= bit;
        if (v > volume_burst_max) volume_burst_max = v;

        for (channels = 0, t = volume_burst_mask; t; t >>= 1) channels += (t & 1);

        if (channels >= VOLUME_BURST_MIN_CHANNELS && started_track == NULL) {
            /* Between songs the game sends the stop zeroes and the next song's own start volumes: not the slider. */
            if (channels == VOLUME_BURST_MIN_CHANNELS && volume_log_count < VOLUME_LOG_LIMIT) {
                volume_log_count++;
                core_log("[VOLUME] ignored burst between songs (highest %.2f), master stays %.2f", (float)volume_burst_max / 127.0f, master_volume());
            }
        } else if (channels >= VOLUME_BURST_MIN_CHANNELS) {
            volume_master = volume_burst_max;
            if (volume_master != prev_master) {
                if (!track_follow_volume && audio_is_playing()) {
                    if (!volume_lock_logged) {
                        volume_lock_logged = 1;
                        core_log("[VOLUME] Game volume changes ignored for this track (vol=0)");
                    }
                } else {
                    float eff = track_volume * master_volume();
                    audio_set_volume(eff);
                    if (volume_log_count < VOLUME_LOG_LIMIT) {
                        volume_log_count++;
                        core_log("[VOLUME] master %.2f -> %.2f (burst of %d channels, mask=0x%04X) effective=%.2f playing=%d",
                                 (float)prev_master / 127.0f, master_volume(), channels, (unsigned)volume_burst_mask, eff, audio_is_playing());
                    }
                }
            }
        } else if (volume_ignored_logged < 5) {
            volume_ignored_logged++;
            core_log("[VOLUME] ignored single-channel CC7 (song fade/mix): ch=%u val=%u", (unsigned)(status & 0x0F), (unsigned)v);
        }
        return;
    }

    /* Log the first occurrence of every other controller (e.g. CC11 expression) */
    if (cmd == 0xB0 && data1 < 128 && data1 != 0x7B && data1 != 0x78 && !seen_cc[data1]) {
        seen_cc[data1] = 1;
        core_log("[CTRL] First CC#%u seen: ch=%u val=%u playing=%d", (unsigned)data1, (unsigned)(status & 0x0F), (unsigned)data2, audio_is_playing());
    }

    /* All Notes Off / All Sound Off: song stopped or a new one is about to start */
    if (cmd == 0xB0 && (data1 == 0x7B || data1 == 0x78)) {
        if (captured_events > 0) {
            core_game_stop();
        }
        return;
    }

    if (cmd == 0xC0 || (cmd == 0x90 && data2 > 0)) {
        if (captured_events < CAPTURE_LIMIT) {
            if (captured_events == 0) {
                t_first_ms = now_ms();
                refresh_pack();                     /* pick the right .ost before the first lookup */
            }
            current_hash ^= status;
            current_hash *= FNV_PRIME;
            current_hash ^= data1;
            current_hash *= FNV_PRIME;
            captured_events++;

            /* Hashes of shorter prefixes, so a pack author can choose how early each song can be identified */
            if (captured_events >= 4 && captured_events < CAPTURE_LIMIT && (captured_events % 2) == 0) {
                core_log("[PREFIX] events=%d hash=0x%08X at +%.0f ms", captured_events, current_hash, now_ms() - t_first_ms);
            }

            /* Early identification: an entry written as 0xHASH@N matches after N events */
            if (!started_track && pack && captured_events < CAPTURE_LIMIT) {
                const ost_track *t = ost_find(pack, current_hash, captured_events);
                if (t) {
                    core_log("[TRACK DETECTED] Early match after %d events, hash 0x%08X", captured_events, current_hash);
                    start_track(t, captured_events);
                }
            }

            if (captured_events == CAPTURE_LIMIT) finish_fingerprint(status, data1);
        }
    }
}

void core_process_long_msg(const uint8_t *data, uint32_t length) {
    if (!data || length == 0) return;
    core_log("[LONG MSG] len=%u first=%02X %02X %02X %02X",
             length,
             length > 0 ? data[0] : 0,
             length > 1 ? data[1] : 0,
             length > 2 ? data[2] : 0,
             length > 3 ? data[3] : 0);
}
