/**
 * @file    decoder.h
 * @brief   Unified pull-model decoder front-end.
 *
 * Formats (software configuration.txt): MP3, M4A/AAC, FLAC, WAV, Opus,
 * AAC(ADTS) - plus DSD (DSF/DFF), which bypasses PCM decode entirely and
 * is handled by audio/dsd.c.
 *
 * Backends (third_party/, see README):
 *   .mp3          dr_mp3
 *   .flac         dr_flac
 *   .wav          dr_wav
 *   .m4a/.mp4     mp4idx (tables read from the card) + Helix AAC
 *   .aac          Helix AAC (ADTS)
 *   .opus/.ogg    minimal Ogg page demux (ogg_min.c) + libopus
 *
 * Output is always interleaved stereo int32_t, 24-bit audio in the top
 * bits (matching the SAI 32-bit slot / CS43131 32-bit channel config).
 * Mono sources are upmixed. Sample rate is the *source* rate; the
 * pipeline resamples non-44.1-family rates (audio/resampler.c).
 */
#ifndef DECODER_H
#define DECODER_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    DEC_FMT_UNKNOWN, DEC_FMT_MP3, DEC_FMT_FLAC, DEC_FMT_WAV,
    DEC_FMT_M4A, DEC_FMT_AAC, DEC_FMT_OPUS, DEC_FMT_DSD,
} dec_format_t;

typedef struct {
    dec_format_t format;
    uint32_t     sample_rate;
    uint8_t      channels;        /* source channels (output always 2)    */
    uint32_t     duration_ms;     /* 0 if unknown                         */
    uint32_t     bitrate_kbps;    /* 0 if unknown                         */
} dec_info_t;

dec_format_t dec_format_from_path(const char *path);

bool dec_open(const char *path, dec_info_t *info);
/* Returns frames produced (stereo pairs); 0 = end of stream.             */
uint32_t dec_read(int32_t *pcm, uint32_t max_frames);
bool dec_seek_ms(uint32_t ms);
uint32_t dec_tell_ms(void);
void dec_close(void);

/* 3.0.0 library check: open (and for AAC decode one frame), then close.
 * Skips slow whole-file scans. Must not be called while a track is open.
 * dec_last_error() says why the last open failed.                        */
bool dec_probe(const char *path);
const char *dec_last_error(void);
bool        dec_last_was_he(void);   /* HE-AAC (SBR): untested on hardware */

/* 3.1.0: the open MP3's seek map (frame starts noted while it plays and
 * seeks), so a long file can be resumed without reading it from the
 * start. export: bytes written (0 = none / not MP3 / too small); import:
 * false if the map doesn't belong to this file. changes counts map
 * additions since the open or the last import.                          */
uint32_t dec_seekmap_export(void *buf, uint32_t max);
bool     dec_seekmap_import(const void *buf, uint32_t len);
uint32_t dec_seekmap_changes(void);
#define  DEC_SEEKMAP_MAX  (28u + 256u * 8u)

#endif /* DECODER_H */
