/**
 * @file    mp4idx.h
 * @brief   M4A/MP4 audio-track index read from the card (3.0.0).
 *
 * Replaces minimp4's in-RAM sample tables for playback. minimp4 copied
 * every frame's size, offset, timestamp and duration into the heap
 * (12-20 bytes per AAC frame: a 3-minute song needed ~155 KB, more than
 * the heap could give next to the decoder). This reader parses the moov
 * box once, remembers where the stsz / stco / stsc / stts tables are in
 * the file, and reads them through small caches as playback reaches
 * them. RAM use is ~1.7 KB whatever the length, and all of it lives in
 * the decoder union (audio/decoder.c), not the heap.
 *
 * Timestamps are not lost: the stts table (time-to-sample runs, usually
 * 1-3 entries) is read from the card on demand, so mp4idx_sample_at() /
 * mp4idx_time_of() give the exact time of any frame - what scrubbing
 * needs - without a per-frame table in RAM.
 *
 * Reads only: nothing is ever written to the card.
 */
#ifndef MP4IDX_H
#define MP4IDX_H

#include <stdbool.h>
#include <stdint.h>
#include "ff.h"

#define MP4IDX_DSI_MAX   64u
#define MP4IDX_SZ_CACHE  128u          /* stsz entries (512 B)            */
#define MP4IDX_CO_CACHE  32u           /* chunk offsets (256 B)           */

typedef enum {
    MP4_OK = 0,
    MP4_ERR_IO,            /* read error / not an MP4                      */
    MP4_ERR_NO_AUDIO,      /* no sound track                               */
    MP4_ERR_FRAGMENTED,    /* moof/mvex: streaming (DASH) download         */
    MP4_ERR_ALAC,          /* Apple Lossless                               */
    MP4_ERR_ENCRYPTED,     /* enca / drms (DRM)                            */
    MP4_ERR_CODEC,         /* not AAC (mp4a with another object type...)   */
    MP4_ERR_CHANNELS,      /* more than 2 channels                         */
    MP4_ERR_TABLES,        /* missing or unsupported sample tables         */
} mp4_err_t;

typedef struct {
    FIL      f;                        /* own handle: no seek ping-pong   */
    bool     open;
    /* track */
    uint32_t timescale;
    uint64_t duration;                 /* in timescale units              */
    uint32_t samplerate;               /* from the sample entry           */
    uint8_t  channels;
    uint8_t  aot;                      /* AAC object type from the DSI    */
    uint8_t  dsi[MP4IDX_DSI_MAX];
    uint8_t  dsi_len;
    uint8_t  trak_no;                  /* ordinal of the audio trak       */
    /* tables: file offsets of the first entry, entry counts              */
    uint32_t n_samples;
    uint32_t stsz_const;               /* !=0: every frame this size      */
    uint64_t stsz_off;
    uint64_t stco_off;  uint32_t n_chunks;  bool co64;
    uint64_t stsc_off;  uint32_t n_stsc;
    uint64_t stts_off;  uint32_t n_stts;
    /* caches                                                             */
    uint32_t sz[MP4IDX_SZ_CACHE];  uint32_t sz_base, sz_n;
    uint64_t co[MP4IDX_CO_CACHE];  uint32_t co_base, co_n;
    /* sequential iterator                                                */
    uint32_t cur;                      /* next sample                     */
    uint32_t chunk;                    /* its chunk (0-based)             */
    uint32_t in_chunk;                 /* its index within the chunk      */
    uint32_t spc;                      /* samples per chunk, this run     */
    uint32_t stsc_i;                   /* current stsc entry              */
    uint32_t next_first;               /* first chunk (0-based) of next   */
    uint64_t pos;                      /* byte offset of sample `cur`     */
} mp4idx_t;

/* Parse the moov of an open file (path is opened again for the index
 * handle). Fills track info; on failure returns why.                     */
mp4_err_t mp4idx_open(mp4idx_t *x, const char *path);
void      mp4idx_close(mp4idx_t *x);

/* Offset and size of the next frame; false at the end or on error.       */
bool      mp4idx_next(mp4idx_t *x, uint64_t *off, uint32_t *size);
/* Position the iterator on frame `s` (clamped to the end).                */
bool      mp4idx_seek(mp4idx_t *x, uint32_t s);

/* Timestamps from stts (timescale units).                                 */
uint32_t  mp4idx_sample_at(mp4idx_t *x, uint64_t t);
uint64_t  mp4idx_time_of(mp4idx_t *x, uint32_t s);

/* Human-readable reason, for the library check.                           */
const char *mp4idx_err_text(mp4_err_t e);

#endif /* MP4IDX_H */
