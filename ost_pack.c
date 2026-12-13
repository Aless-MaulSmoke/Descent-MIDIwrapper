/*
 * ost_pack.c  -  Music package loader: parses tracks.ini and reads audio files from a .ost
 *                (a renamed zip, read with miniz), an open folder, or a legacy tracks.ini.
 *
 * Part of: DOSBox Digital OST Wrapper
 * Credits: Aless (MaulSmoke) - project management and code review
 *          Gemini            - alpha version
 *          Claude Code       - final version
 * Created: 2026-12-07   Last modified: 2026-12-07
 * License: MIT (see the LICENSE file)
 */

#define _CRT_SECURE_NO_WARNINGS
#include "ost_pack.h"
#include "midi_core.h"

#include "third_party/miniz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OST_MAX_TRACKS 256

struct ost_pack {
    int           is_zip;
    mz_zip_archive zip;
    char          root[600];   /* folder / legacy mode */
    char          base[512];
    int           count;
    ost_track     tracks[OST_MAX_TRACKS];
};

static const char *base_name(const char *p) {
    const char *s = p;
    for (; *p; ++p) {
        if (*p == '/' || *p == '\\') s = p + 1;
    }
    return s;
}

static char *trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static void *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    long n;
    void *buf;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    buf = malloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *size = (size_t)n;
    return buf;
}

/* Line format:  0xHASH[@EVENTS] = path | loop(0/1) | volume(0.0-1.0) | stop(1/0) | vol(1/0)   ('#' or ';' = comment)
   Only the path is required. Defaults: loop=1, volume=1.0, stop=1, vol=1, EVENTS=24. */
static void parse_line(ost_pack *p, char *line) {
    char *eq, *rhs, *bar, *at, *key;
    int events = 24;
    char *fields[5] = { NULL, NULL, NULL, NULL, NULL };
    int nf = 0;
    uint32_t hash;
    ost_track *t;

    line = trim(line);
    if (!*line || *line == '#' || *line == ';') return;
    eq = strchr(line, '=');
    if (!eq) return;
    *eq = 0;
    key = trim(line);
    at = strchr(key, '@');
    if (at) {
        *at = 0;
        events = atoi(at + 1);
        if (events < 1 || events > 24) events = 24;
    }
    hash = (uint32_t)strtoul(trim(key), NULL, 16);
    if (hash == 0) return;

    rhs = eq + 1;
    while (nf < 5) {
        fields[nf++] = rhs;
        bar = strchr(rhs, '|');
        if (!bar) break;
        *bar = 0;
        rhs = bar + 1;
    }
    fields[0] = trim(fields[0]);
    if (!*fields[0]) return;

    t = &p->tracks[p->count];
    t->hash = hash;
    strncpy(t->path, fields[0], sizeof(t->path) - 1);
    t->path[sizeof(t->path) - 1] = 0;
    t->loop = (nf > 1) ? (atoi(trim(fields[1])) != 0) : 1;
    t->volume = (nf > 2) ? (float)atof(trim(fields[2])) : 1.0f;
    if (t->volume < 0.0f) t->volume = 0.0f;
    t->obey_stop = (nf > 3) ? (atoi(trim(fields[3])) != 0) : 1;
    t->follow_volume = (nf > 4) ? (atoi(trim(fields[4])) != 0) : 1;
    t->events = events;
    p->count++;
}

static void parse_ini(ost_pack *p, const char *text, size_t len) {
    size_t i = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) i = 3; /* UTF-8 BOM */
    while (i < len && p->count < OST_MAX_TRACKS) {
        char line[512];
        size_t s = i, n;
        while (i < len && text[i] != '\n') i++;
        n = i - s;
        if (i < len) i++;
        if (n >= sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, text + s, n);
        line[n] = 0;
        parse_line(p, line);
    }
}

static int try_open_zip(ost_pack *p, const char *path) {
    size_t sz = 0;
    void *ini;
    p->count = 0;
    memset(&p->zip, 0, sizeof(p->zip));
    if (!mz_zip_reader_init_file(&p->zip, path, 0)) return 0;
    ini = mz_zip_reader_extract_file_to_heap(&p->zip, "tracks.ini", &sz, MZ_ZIP_FLAG_IGNORE_PATH);
    if (!ini) {
        core_log("[OST] '%s' has no tracks.ini", path);
        mz_zip_reader_end(&p->zip);
        return 0;
    }
    parse_ini(p, (const char *)ini, sz);
    mz_free(ini);
    if (p->count == 0) {
        core_log("[OST] '%s': tracks.ini has no valid entries", path);
        mz_zip_reader_end(&p->zip);
        return 0;
    }
    p->is_zip = 1;
    return 1;
}

static int try_open_folder(ost_pack *p, const char *root) {
    char path[700];
    size_t sz = 0;
    char *ini;
    p->count = 0;
    snprintf(path, sizeof(path), "%s/tracks.ini", root);
    ini = (char *)read_file(path, &sz);
    if (!ini) return 0;
    parse_ini(p, ini, sz);
    free(ini);
    if (p->count == 0) return 0;
    p->is_zip = 0;
    snprintf(p->root, sizeof(p->root), "%s", root);
    return 1;
}

ost_pack *ost_open(const char *base_dir, const char *game) {
    char path[700];
    ost_pack *p = (ost_pack *)calloc(1, sizeof(ost_pack));
    if (!p) return NULL;
    snprintf(p->base, sizeof(p->base), "%s", base_dir);

    if (game && game[0]) {
        snprintf(path, sizeof(path), "%s/music/%s.ost", base_dir, game);
        if (try_open_zip(p, path)) {
            core_log("[OST] Loaded package: %s (%d tracks)", path, p->count);
            return p;
        }
        snprintf(path, sizeof(path), "%s/music/%s", base_dir, game);
        if (try_open_folder(p, path)) {
            core_log("[OST] Loaded open folder: %s (%d tracks)", path, p->count);
            return p;
        }
    }
    if (try_open_folder(p, base_dir)) {
        core_log("[OST] Loaded legacy tracks.ini from %s (%d tracks)", base_dir, p->count);
        return p;
    }
    core_log("[OST] No .ost package found for game '%s' (looked in %s/music/)", (game && game[0]) ? game : "(unknown)", base_dir);
    free(p);
    return NULL;
}

void ost_close(ost_pack *p) {
    if (!p) return;
    if (p->is_zip) mz_zip_reader_end(&p->zip);
    free(p);
}

const ost_track *ost_find(const ost_pack *p, uint32_t hash, int events) {
    int i;
    if (!p) return NULL;
    for (i = 0; i < p->count; ++i) {
        if (p->tracks[i].hash == hash && p->tracks[i].events == events) return &p->tracks[i];
    }
    return NULL;
}

void *ost_read(ost_pack *p, const char *path, size_t *size) {
    void *d = NULL;
    char full[1300];
    if (!p || !path || !size) return NULL;
    *size = 0;
    if (p->is_zip) {
        d = mz_zip_reader_extract_file_to_heap(&p->zip, path, size, 0);
        if (!d) d = mz_zip_reader_extract_file_to_heap(&p->zip, base_name(path), size, MZ_ZIP_FLAG_IGNORE_PATH);
    } else {
        snprintf(full, sizeof(full), "%s/%s", p->root, path);
        d = read_file(full, size);
        if (!d) {
            snprintf(full, sizeof(full), "%s/%s", p->root, base_name(path));
            d = read_file(full, size);
        }
        if (!d) {
            snprintf(full, sizeof(full), "%s/%s", p->base, path);
            d = read_file(full, size);
        }
    }
    return d;
}
