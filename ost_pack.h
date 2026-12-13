/*
 * ost_pack.h  -  Interface of the music package loader (.ost / open folder / legacy tracks.ini).
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#ifndef OST_PACK_H
#define OST_PACK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t hash;
    char     path[160];   /* as written in tracks.ini */
    int      loop;
    float    volume;      /* 0.0 .. 1.0 */
    int      obey_stop;   /* 1 = the game's stop signal stops this track (default); 0 = ignore it, play to the end */
    int      follow_volume; /* 1 = follows the game's volume changes (default); 0 = keeps the level it started with */
    int      events;      /* fingerprint length this entry matches: 24 (default) or fewer for early identification */
} ost_track;

typedef struct ost_pack ost_pack;

/* Search order:
     1. <base>/music/<game>.ost          (zip: tracks.ini + audio files, read from disk into RAM on demand)
     2. <base>/music/<game>/tracks.ini   (open folder, for modders)
     3. <base>/tracks.ini                (legacy / single-game layout)
   Returns NULL if nothing usable was found. */
ost_pack *ost_open(const char *base_dir, const char *game);
void      ost_close(ost_pack *pack);

/* Finds the entry whose fingerprint is 'hash' after exactly 'events' note/program events. */
const ost_track *ost_find(const ost_pack *pack, uint32_t hash, int events);

/* Returns a malloc-compatible buffer (release with free()) or NULL. */
void *ost_read(ost_pack *pack, const char *path, size_t *size);

#ifdef __cplusplus
}
#endif

#endif
