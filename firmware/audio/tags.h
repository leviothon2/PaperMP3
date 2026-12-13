/**
 * @file    tags.h
 * @brief   Metadata extraction: title/artist/album + embedded album art.
 *
 * Parsers: ID3v2.3/2.4 (mp3/aac), FLAC VORBIS_COMMENT + PICTURE, MP4
 * ilst (m4a), OpusTags. 3.0.0: strings are UTF-8 (2.x cut them to ASCII);
 * the screen draws non-ASCII characters from /.eplayer/glyphs.bin.
 *
 * Album art: tags_read() only finds embedded JPEG/PNG art (ID3 APIC,
 * FLAC PICTURE, MP4 covr). 2.9.0: decoding moved out of playback into the
 * library build (app/artcache.c), which stores an 8-bit gray copy per
 * album in /.eplayer/art/. 2.9.1: 136x136 (18 mm on the glass), PNG and
 * progressive JPEG too (app/imgdec.c).
 */
#ifndef TAGS_H
#define TAGS_H

#include <stdbool.h>
#include <stdint.h>

#define TAG_STR_MAX  96
#define ART_SIZE     136          /* 2.9.1: 136x136 = 18 mm (130 = 17.25) */

typedef struct { uint32_t off, len; } tags_art_t;   /* embedded JPEG/PNG   */

typedef struct {
    char title [TAG_STR_MAX];
    char artist[TAG_STR_MAX];
    char album [TAG_STR_MAX];
    char albumartist[TAG_STR_MAX];   /* 2.6.0: library grouping          */
    uint16_t track;                  /* track number, 0 = unknown        */
    uint8_t  disc;                   /* disc number, 0 = unknown         */
    bool has_art;
} track_tags_t;

/* Reads tags; if art is non-NULL and the file embeds JPEG art, stores its
 * byte range in *art and sets has_art (nothing is decoded).               */
bool tags_read(const char *path, track_tags_t *tags, tags_art_t *art);

/* Called between file reads while tags are parsed (2.6.0 gapless: keeps
 * the audio ring topped up). The hook may read other files but must not
 * touch this one. NULL = none.                                           */
void tags_set_idle_hook(void (*hook)(void));

#endif /* TAGS_H */
