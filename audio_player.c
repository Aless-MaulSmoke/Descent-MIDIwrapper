/*
 * audio_player.c  -  Digital audio player: miniaudio engine with stb_vorbis streaming from RAM.
 *                    Every access from the audio thread is guarded, so stopping a track can never
 *                    free memory that is still being read.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-08
 * License: MIT (see the LICENSE file)
 */

#define _CRT_SECURE_NO_WARNINGS
#include "audio_player.h"
#include "midi_core.h"

/* Header-only use of the third-party libs. Their implementations live in audio_impl.c. */
#include "third_party/miniaudio.h"

#define STB_VORBIS_HEADER_ONLY
#include "third_party/stb_vorbis.c"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* Custom miniaudio data source (Ogg Vorbis via stb_vorbis, or any      */
/* miniaudio decoder) with a hard guarantee for the audio thread:       */
/*                                                                      */
/*  The miniaudio audio thread calls the callbacks below while the      */
/*  MIDI/emulation thread may stop the track and free its memory at any */
/*  moment. Every callback takes g_lock and checks 'closed'; audio_stop */
/*  sets 'closed' under the same lock BEFORE anything is closed or      */
/*  freed. Result: no read can overlap a free, whatever miniaudio does  */
/*  internally when a sound is uninitialized.                           */
/* ------------------------------------------------------------------ */
typedef struct {
    ma_data_source_base base;     /* must be first */
    int        closed;            /* set under g_lock by audio_stop() */
    int        loop;              /* 1 = the sound loops */
    int        ended;             /* the track has finished: played to its end, or faded out after a stop request */
    int        stop_armed;        /* audio_stop_soon(): after stop_delay_frames the track fades out and ends */
    ma_uint64  stop_delay_frames;
    ma_uint64  fade_frames;
    ma_uint64  fade_pos;
    int        kind;              /* 1 = Ogg (stb_vorbis), 2 = miniaudio decoder */
    ma_uint32  channels;
    ma_uint32  sampleRate;
    ma_uint64  length;
    int        length_known;
} track_source;

static ma_mutex     g_lock;
static int          g_lock_ready = 0;
/* Two alternating slots: a late callback from the previous sound can only ever reach a slot that stays
   'closed' until it is reused two tracks later. A slot is opened for reading only when it is fully built. */
static track_source g_src_slot[2];
static track_source *g_src = &g_src_slot[0];
static int          g_slot = 0;
static int          g_src_ready = 0;
static stb_vorbis  *g_vorbis = NULL;
static ma_decoder   g_dec;
static int          g_dec_ready = 0;
static void        *g_data = NULL;      /* compressed file in RAM, owned by the player */

static ma_result src_on_read(ma_data_source *pDS, void *pFramesOut, ma_uint64 frameCount, ma_uint64 *pFramesRead) {
    track_source *s = (track_source *)pDS;
    ma_result result = MA_AT_END;
    ma_uint64 total = 0;

    ma_mutex_lock(&g_lock);
    if (!s->closed && !s->ended) {
        if (s->kind == 1) {
            float scratch[4096];
            ma_uint32 ch = s->channels ? s->channels : 1;
            while (total < frameCount) {
                ma_uint64 want = frameCount - total;
                float *dst;
                int got;
                if (pFramesOut) {
                    dst = (float *)pFramesOut + total * ch;
                } else {                                   /* NULL output = skip frames */
                    dst = scratch;
                    if (want > 4096 / ch) want = 4096 / ch;
                }
                got = stb_vorbis_get_samples_float_interleaved(g_vorbis, (int)ch, dst, (int)(want * ch));
                if (got <= 0) break;
                total += (ma_uint64)got;
            }
            result = (total == 0) ? MA_AT_END : MA_SUCCESS;
        } else {
            result = ma_data_source_read_pcm_frames((ma_data_source *)&g_dec, pFramesOut, frameCount, &total);
        }
    }
    /* Pending stop: keep full volume during the delay, then fade to silence and end the track. All in the audio
       thread, under the lock, so it is exact and cannot race with the caller. */
    if (!s->closed && s->stop_armed && pFramesOut && total > 0) {
        float *p = (float *)pFramesOut;
        ma_uint32 ch = s->channels ? s->channels : 1, c;
        ma_uint64 i;
        for (i = 0; i < total; ++i) {
            float g = 1.0f;
            if (s->stop_delay_frames > 0) {
                s->stop_delay_frames--;
            } else if (s->fade_pos < s->fade_frames) {
                g = 1.0f - (float)s->fade_pos / (float)s->fade_frames;
                s->fade_pos++;
            } else {
                g = 0.0f;
            }
            for (c = 0; c < ch; ++c) p[i * ch + c] *= g;
        }
        if (s->stop_delay_frames == 0 && s->fade_pos >= s->fade_frames) s->ended = 1;   /* fully faded out */
    }
    if (!s->closed && !s->loop && result == MA_AT_END && total == 0) s->ended = 1;
    ma_mutex_unlock(&g_lock);

    if (pFramesRead) *pFramesRead = total;
    return result;
}

static ma_result src_on_seek(ma_data_source *pDS, ma_uint64 frameIndex) {
    track_source *s = (track_source *)pDS;
    ma_result result = MA_INVALID_OPERATION;

    ma_mutex_lock(&g_lock);
    if (!s->closed && !s->ended) {
        if (s->kind == 1) {
            if (frameIndex == 0) {
                stb_vorbis_seek_start(g_vorbis);
                result = MA_SUCCESS;
            } else {
                result = stb_vorbis_seek(g_vorbis, (unsigned int)frameIndex) ? MA_SUCCESS : MA_INVALID_OPERATION;
            }
        } else {
            result = ma_data_source_seek_to_pcm_frame((ma_data_source *)&g_dec, frameIndex);
        }
    }
    ma_mutex_unlock(&g_lock);
    return result;
}

/* Format, cursor and length never touch the decoders: values were cached when the track was opened. */
static ma_result src_on_get_data_format(ma_data_source *pDS, ma_format *pFormat, ma_uint32 *pChannels, ma_uint32 *pSampleRate, ma_channel *pChannelMap, size_t channelMapCap) {
    track_source *s = (track_source *)pDS;
    if (pFormat)     *pFormat = ma_format_f32;
    if (pChannels)   *pChannels = s->channels;
    if (pSampleRate) *pSampleRate = s->sampleRate;
    if (pChannelMap) ma_channel_map_init_standard(ma_standard_channel_map_default, pChannelMap, channelMapCap, s->channels);
    return MA_SUCCESS;
}

static ma_result src_on_get_cursor(ma_data_source *pDS, ma_uint64 *pCursor) {
    (void)pDS;
    if (pCursor) *pCursor = 0;
    return MA_NOT_IMPLEMENTED;
}

static ma_result src_on_get_length(ma_data_source *pDS, ma_uint64 *pLength) {
    track_source *s = (track_source *)pDS;
    if (!s->length_known) return MA_NOT_IMPLEMENTED;
    if (pLength) *pLength = s->length;
    return MA_SUCCESS;
}

static ma_data_source_vtable g_src_vtable = {
    src_on_read,
    src_on_seek,
    src_on_get_data_format,
    src_on_get_cursor,
    src_on_get_length,
    NULL,
    0
};

/* ------------------------------------------------------------------ */
/* Player state (single music track at a time)                         */
/* ------------------------------------------------------------------ */
static ma_engine  g_engine;
static int        g_engine_state = 0;     /* 0 = not started, 1 = ready, -1 = failed */
static ma_sound   g_sound;
static int        g_sound_active = 0;

static int has_ext(const char *name, const char *ext) {
    size_t n = name ? strlen(name) : 0, e = strlen(ext), i;
    if (n < e) return 0;
    for (i = 0; i < e; ++i) {
        if (tolower((unsigned char)name[n - e + i]) != ext[i]) return 0;
    }
    return 1;
}

static int ensure_lock(void) {
    if (g_lock_ready) return 1;
    if (ma_mutex_init(&g_lock) != MA_SUCCESS) {
        core_log("[AUDIO] could not create the audio lock - digital music disabled");
        return 0;
    }
    g_lock_ready = 1;
    return 1;
}

static int ensure_engine(void) {
    clock_t c0;
    if (g_engine_state != 0) return g_engine_state > 0;
    c0 = clock();
    {
        ma_engine_config cfg = ma_engine_config_init();
        ma_result r = ma_engine_init(&cfg, &g_engine);
        if (r != MA_SUCCESS) {
            core_log("[AUDIO] ma_engine_init failed (%d) - digital music disabled", (int)r);
            g_engine_state = -1;
            return 0;
        }
    }
    g_engine_state = 1;
    core_log("[AUDIO] Engine ready (device %u Hz, init %.0f ms)", (unsigned)ma_engine_get_sample_rate(&g_engine),
             (double)(clock() - c0) * 1000.0 / (double)CLOCKS_PER_SEC);
    return 1;
}

void audio_stop(void) {
    if (!(g_sound_active || g_src_ready || g_vorbis || g_dec_ready || g_data)) return;   /* nothing to stop */
    core_trace("audio_stop: enter");

    /* 1. From now on the audio thread cannot touch the decoders or the file buffer. Waits for a read in flight. */
    if (g_src_ready && g_lock_ready) {
        ma_mutex_lock(&g_lock);
        g_src->closed = 1;
        ma_mutex_unlock(&g_lock);
    }
    /* 2. Detach the sound from the engine. */
    if (g_sound_active) {
        ma_sound_uninit(&g_sound);
        g_sound_active = 0;
    }
    /* 3. Only now release everything. */
    if (g_src_ready) { ma_data_source_uninit(&g_src->base); g_src_ready = 0; }
    if (g_vorbis)    { stb_vorbis_close(g_vorbis); g_vorbis = NULL; }
    if (g_dec_ready) { ma_decoder_uninit(&g_dec); g_dec_ready = 0; }
    if (g_data)      { free(g_data); g_data = NULL; }

    core_trace("audio_stop: leave");
}

int audio_play(void *data, size_t size, const char *name, int loop, float volume) {
    const char *nm = name ? name : "?";
    ma_data_source_config dsc;

    audio_stop();
    if (!data || size == 0) { free(data); return 0; }
    if (!ensure_engine() || !ensure_lock()) { free(data); return 0; }

    core_trace("audio_play: enter");
    g_data = data;                       /* from here on audio_stop() owns and frees it */
    g_slot ^= 1;                         /* use the other slot than the previous track */
    g_src = &g_src_slot[g_slot];
    ma_mutex_lock(&g_lock);
    memset(g_src, 0, sizeof(*g_src));
    g_src->closed = 1;                   /* not readable until it is completely built */
    g_src->loop = loop ? 1 : 0;
    ma_mutex_unlock(&g_lock);

    if (has_ext(nm, ".ogg")) {
        stb_vorbis_info info;
        int err = 0;

        g_vorbis = stb_vorbis_open_memory((const unsigned char *)data, (int)size, &err, NULL);
        if (!g_vorbis) {
            core_log("[AUDIO] stb_vorbis could not open '%s' (error %d)", nm, err);
            audio_stop();
            return 0;
        }
        info = stb_vorbis_get_info(g_vorbis);
        g_src->kind = 1;
        g_src->channels = (ma_uint32)info.channels;
        g_src->sampleRate = (ma_uint32)info.sample_rate;
        g_src->length = (ma_uint64)stb_vorbis_stream_length_in_samples(g_vorbis);
        g_src->length_known = 1;
        if (g_src->channels == 0 || g_src->length == 0) {
            core_log("[AUDIO] '%s' is empty or invalid", nm);
            audio_stop();
            return 0;
        }
    } else {
        ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 0, 0);
        ma_format fmt;
        ma_uint32 ch = 0, rate = 0;
        ma_result r = ma_decoder_init_memory(data, size, &dcfg, &g_dec);

        if (r != MA_SUCCESS) {
            core_log("[AUDIO] miniaudio decoder could not open '%s' (%d)", nm, (int)r);
            audio_stop();
            return 0;
        }
        g_dec_ready = 1;
        if (ma_data_source_get_data_format((ma_data_source *)&g_dec, &fmt, &ch, &rate, NULL, 0) != MA_SUCCESS || ch == 0) {
            core_log("[AUDIO] could not read the format of '%s'", nm);
            audio_stop();
            return 0;
        }
        g_src->kind = 2;
        g_src->channels = ch;
        g_src->sampleRate = rate;
        g_src->length_known = (ma_data_source_get_length_in_pcm_frames((ma_data_source *)&g_dec, &g_src->length) == MA_SUCCESS);
    }

    dsc = ma_data_source_config_init();
    dsc.vtable = &g_src_vtable;
    if (ma_data_source_init(&dsc, &g_src->base) != MA_SUCCESS) {
        core_log("[AUDIO] ma_data_source_init failed");
        audio_stop();
        return 0;
    }
    g_src_ready = 1;

    ma_mutex_lock(&g_lock);
    g_src->closed = 0;                   /* fully built: the audio thread may read it from now on */
    ma_mutex_unlock(&g_lock);

    if (ma_sound_init_from_data_source(&g_engine, (ma_data_source *)g_src, MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &g_sound) != MA_SUCCESS) {
        core_log("[AUDIO] ma_sound_init_from_data_source failed");
        audio_stop();
        return 0;
    }
    g_sound_active = 1;
    ma_sound_set_looping(&g_sound, loop ? MA_TRUE : MA_FALSE);
    ma_sound_set_volume(&g_sound, volume);
    ma_sound_start(&g_sound);

    core_log("[AUDIO] Playing '%s' (loop=%d, volume=%.2f, track %u Hz, device %u Hz)", nm, loop ? 1 : 0, volume,
             (unsigned)g_src->sampleRate, (unsigned)ma_engine_get_sample_rate(&g_engine));
    core_trace("audio_play: leave");
    return 1;
}

void audio_set_volume(float volume) {
    if (g_sound_active) ma_sound_set_volume(&g_sound, volume);
}

/* 1 while a track is loaded and still sounding. Not playing any more: a track that played to its end, or one whose
   stop has been committed (the grace delay of audio_stop_soon() is over and it is fading out). */
int audio_is_playing(void) {
    int playing;
    if (!g_sound_active) return 0;
    ma_mutex_lock(&g_lock);
    playing = g_src_ready && !g_src->closed && !g_src->ended && !(g_src->stop_armed && g_src->stop_delay_frames == 0);
    ma_mutex_unlock(&g_lock);
    return playing;
}

void audio_stop_soon(int delay_ms, int fade_ms) {
    if (!g_sound_active || !g_lock_ready) return;
    ma_mutex_lock(&g_lock);
    if (g_src_ready && !g_src->closed && !g_src->ended &&
        !(g_src->stop_armed && g_src->stop_delay_frames == 0)) {          /* a fade already under way is never restarted */
        ma_uint64 rate = g_src->sampleRate ? g_src->sampleRate : 44100;
        g_src->stop_armed = 1;
        g_src->stop_delay_frames = (ma_uint64)(delay_ms > 0 ? delay_ms : 0) * rate / 1000;
        g_src->fade_frames = (ma_uint64)(fade_ms > 0 ? fade_ms : 0) * rate / 1000;
        g_src->fade_pos = 0;
    }
    ma_mutex_unlock(&g_lock);
}

int audio_cancel_stop(void) {
    int ok = 1;
    if (!g_sound_active || !g_lock_ready) return 1;
    ma_mutex_lock(&g_lock);
    if (g_src_ready && g_src->stop_armed) {
        if (g_src->stop_delay_frames > 0 && g_src->fade_pos == 0) {
            g_src->stop_armed = 0;           /* still inside the grace delay: nothing was audible */
            g_src->stop_delay_frames = 0;
        } else {
            ok = 0;                          /* too late: the track is already fading out */
        }
    }
    ma_mutex_unlock(&g_lock);
    return ok;
}

void audio_shutdown(void) {
    audio_stop();
    if (g_engine_state > 0) ma_engine_uninit(&g_engine);
    g_engine_state = 0;
    if (g_lock_ready) { ma_mutex_uninit(&g_lock); g_lock_ready = 0; }
}
