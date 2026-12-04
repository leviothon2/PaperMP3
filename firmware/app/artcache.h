/**
 * @file    artcache.h
 * @brief   Album art cache (2.9.0): decoded once at library build, loaded at playback.
 *
 * Before 2.9.0 the player decoded the embedded JPEG on every track change
 * (picojpeg, full resolution below ~960 px, 255-byte seeks) - the ~3 s on
 * a skip. Now the library's art pass decodes each album's cover once into
 * a 130x130 8-bit gray file in the hidden /.eplayer/art/ folder:
 *
 *   /.eplayer/art/XXXXXXXX.gra   16-byte header + 130*130 gray bytes
 *
 * and playback only reads that file (one 17 KB read). The key is the
 * album as the library groups it: album artist (else artist) + album,
 * case-insensitive, both cut to the library's 55 characters. Untagged
 * albums ("Unknown album") are keyed by the track's folder instead.
 *
 * Art source per album: embedded art of one of its first four tracks,
 * else cover / folder / front / albumart (.jpg or .png) in the first
 * track's folder. 2.9.1: JPEG (baseline and progressive) and PNG, by
 * app/imgdec.c (picojpeg is gone). Covers are decoded only during a
 * library update, which has the device to itself (playback parked), so
 * the decoders use the heap.
 */
#ifndef ARTCACHE_H
#define ARTCACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../audio/tags.h"

#define ARTCACHE_DIR "0:/.eplayer/art"
#define ARTCACHE_COEF_BUDGET (96u * 1024u)   /* progressive JPEG, heap       */

/* Key of the album a track belongs to (from its tags and path).          */
uint32_t artcache_key_for(const track_tags_t *t, const char *path);
/* Same, from the library's stored names (artist/album as grouped).       */
uint32_t artcache_key(const char *artist, const char *album, const char *path);

/* Playback: read the cached art for `key` into out (ART_SIZE^2 bytes).    */
bool artcache_load(uint32_t key, uint8_t *out);
bool artcache_exists(uint32_t key);

/* ---- build job (library art pass), one album at a time ---------------- */
size_t artcache_workspace_bytes(void);
/* Starts decoding the art of `path` (embedded; with try_folder also the
 * folder's cover files) for `key`. ws: artcache_workspace_bytes() bytes.
 * false = nothing to decode from this file (try the next one).          */
bool artcache_job_start(const char *path, uint32_t key, bool try_folder,
                        void *ws, size_t ws_len);
/* Decodes the cover (all of it: 2.9.1). 1 = written, -1 = failed.        */
int  artcache_job_step(uint32_t slice_ms);
void artcache_job_abort(void);
/* Called every ~25 ms inside a decode (panel service).                  */
void artcache_set_yield(void (*fn)(void));
/* Key of an art job that was running when the device reset (0 = none). */
uint32_t artcache_take_crashed(void);

/* Diagnostics (Power lab page).                                          */
typedef struct {
    uint32_t written, failed, skipped;     /* art pass counters            */
    uint32_t last_decode_ms;               /* last album, wall time        */
    uint32_t last_load_ms;                 /* last playback load           */
} artcache_stats_t;
const artcache_stats_t *artcache_stats(void);
void artcache_stats_reset(void);

#endif /* ARTCACHE_H */
