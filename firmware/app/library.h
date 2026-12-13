/**
 * @file    library.h
 * @brief   Music library index: all songs (A-Z), artists, albums (2.6.0).
 *
 * Built in the background from the tags of every file found by the
 * "Play all" scan, and stored on the SD card in /.eplayer/ as fixed-size
 * record files, so browsing needs only a page of rows in RAM:
 *   tracks.db   tracks sorted by artist, album, disc, track number
 *   artists.db  artists A-Z (album artist if tagged, else artist), each
 *               with its range of albums and tracks
 *   albums.db   albums in artist order, each with its track range
 *   albaz.db    album numbers in A-Z order (the "Albums" list)
 *   songaz.db   track numbers in title A-Z order (the "Music" list)
 *   paths.db    path hash -> track (titles for playlist screens)
 * The build runs a slice at a time from the main loop (playback and the
 * UI keep running) and is skipped when the scan's signature (path list)
 * matches the stored index. Limits: 4096 songs, 1024 artists, 1536 albums.
 *
 * 2.9.0: /.eplayer is hidden, and once the index is READY an art pass
 * decodes each album's cover into /.eplayer/art/ (app/artcache.h).
 * 2.9.1: both run in a full-screen "Updating library" mode the user can't
 * leave (ui.c), so the decoders can use the memory playback would.
 * Outside builds and that pass the 105 KB build arena is lent to the
 * panel's grayscale planner.
 */
#ifndef LIBRARY_H
#define LIBRARY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LIB_NAME_MAX 56

typedef enum {
    LIB_IDLE,          /* not checked since the card was mounted          */
    LIB_SCANNING,      /* directory scan / signature check                */
    LIB_BUILDING,      /* reading tags, sorting, writing the index        */
    LIB_READY,
    LIB_FAILED,        /* no card, no music, or write error               */
} lib_state_t;

typedef struct {
    char     name[LIB_NAME_MAX];
    uint16_t first_album, n_albums;
    uint32_t first_track, n_tracks;
} lib_artist_t;

typedef struct {
    char     name[LIB_NAME_MAX];
    uint16_t artist;
    uint16_t pad;
    uint32_t first_track, n_tracks;
} lib_album_t;

typedef struct {
    char     path[256];
    char     title[LIB_NAME_MAX];
    uint16_t artist, album;
    uint16_t trackno;
    uint8_t  disc;
    uint8_t  pad;
} lib_track_t;

void        library_service(void);       /* main loop: build slices      */
void        library_request(void);       /* UI wants the library         */
void        library_rebuild(void);       /* force a full rebuild         */
void        library_close(void);         /* before unmount / sleep       */
bool        library_try_cached(void);    /* accept index on card (resume)*/
lib_state_t library_state(void);
bool        library_ready(void);
uint8_t     library_progress(void);      /* 0..100 while building        */
uint32_t    library_sig(void);           /* identifies this index        */
bool        library_truncated(void);     /* hit a limit                  */

bool        library_busy(void);          /* build or art pass running    */
/* 2.9.1: a build / art pass runs only while the UI holds the "Updating
 * library" screen (playback parked, heap free). library_wants_exclusive()
 * = work is waiting for it; library_exclusive(true) lets it run.        */
bool        library_wants_exclusive(void);
void        library_exclusive(bool on);
enum { LIB_PHASE_CHECK, LIB_PHASE_SONGS, LIB_PHASE_INDEX, LIB_PHASE_ART, LIB_PHASE_GLYPHS, LIB_PHASE_SORT };
typedef struct { uint8_t phase; uint32_t done, total, skipped; } lib_build_info_t;
void        library_build_info(lib_build_info_t *b);
void        library_art_recheck(void);   /* album art switched back on   */

/* 2.9.0: lend the idle build arena (NULL if busy or too small). Before the
 * library needs it again, the reclaim callback is called.               */
void *library_arena_lend(size_t need);
void  library_arena_return(void);
void  library_set_arena_reclaim(void (*cb)(void));

uint32_t library_track_count(void);
uint32_t library_artist_count(void);
uint32_t library_album_count(void);

bool library_artist(uint32_t idx, lib_artist_t *out);
bool library_album(uint32_t idx, lib_album_t *out);       /* artist order */
bool library_album_az(uint32_t pos, uint32_t *album_idx);
bool library_song_az(uint32_t pos, uint32_t *track_idx);
bool library_track(uint32_t idx, lib_track_t *out);
bool library_track_path(uint32_t idx, char *path, uint32_t len);
/* Title for a file path (playlist screens); false if not in the index. */
bool library_title_for_path(const char *path, char *title, uint32_t len);

/* ---- 3.0.0: library check ---------------------------------------------------
 * Every file is opened during the build the way the player would open it.
 * Files that can't play are left out of the library and of "Play all"
 * (never silently skipped into) and listed with the reason in
 * /.eplayer/problems.txt. A report with counts - plus anything the scan
 * or the limits left out - is shown on a screen that needs OK.          */
enum {
    LIB_R_ALAC, LIB_R_DRM, LIB_R_FRAG, LIB_R_CHANNELS,
    LIB_R_CODEC, LIB_R_DSD256, LIB_R_MEMORY, LIB_R_DAMAGED, LIB_R_N
};
typedef struct {
    uint32_t magic, sig, ack;
    uint32_t songs;                     /* in the library                 */
    uint32_t fail[LIB_R_N];             /* hidden, by reason              */
    uint32_t he_aac;                    /* in, but untested on hardware   */
    uint32_t over_songs, over_artists, over_albums;   /* library limits   */
    uint32_t path_long, path_deep;      /* left out by the scan           */
    uint32_t lists_over, list_entries_over, list_name_long;
    uint32_t organised, organise_failed;               /* auto-organise   */
} lib_report_t;

const char *library_reason_text(unsigned r);
bool        library_report(lib_report_t *out);     /* of the READY index  */
bool        library_report_pending(void);          /* problems, no OK yet */
void        library_report_ack(void);
uint32_t    library_problem_count(void);
bool        library_problem(uint32_t n, char *why, uint32_t wl, char *path, uint32_t pl);
const char *library_playall_path(void);            /* NULL: use the scan  */

#endif /* LIBRARY_H */
