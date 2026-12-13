/**
 * @file    textx.h
 * @brief   Non-ASCII text (3.0.0): glyphs generated onto the card.
 *
 * The built-in fonts are ASCII only (flash is full: a CJK font would be
 * megabytes). Every other character is drawn from /.eplayer/glyphs.bin,
 * which the library update generates: it gathers every character used in
 * the tags, file names and playlist names on the card and copies just
 * those glyphs, in all 8 UI font sizes, out of the font pack.
 *
 * The font pack (/.eplayer/fontpack.bin, ~5 MB: Latin, Greek, Cyrillic,
 * kana, JIS kanji, Hangul) is itself written by the firmware: release
 * builds append it to the firmware update file (tools/bundle_update.py),
 * and the library update copies it out of any such file in /Firmware.
 * Nothing has to be put on the card by hand.
 *
 * File format (both files, little-endian):
 *   header  32 B   "EGP1", u16 version, u8 n_sizes (8), u8 0,
 *                  u32 count, u32 index_off, u32 data_off,
 *                  u8 line_height[8], u32 pack_id
 *   index   count x { u32 codepoint, u32 offset }  (sorted, from data_off)
 *   record  u16 sub[8] (offset of each size from the record start), then
 *           per size: u8 width, u8 advance, rows of ceil(width/8) bytes x
 *           line_height (same layout as the built-in fonts).
 * Size order: ui11, ui14, ui16b, ui17, ui18b, ui19b, ui21, ui23b.
 */
#ifndef TEXTX_H
#define TEXTX_H

#include <stdbool.h>
#include <stdint.h>
#include "../drivers/gfx.h"

#define TEXTX_GLYPHS   "0:/.eplayer/glyphs.bin"
#define TEXTX_PACK     "0:/.eplayer/fontpack.bin"

/* gfx glyph provider (gfx_set_xglyph).                                    */
bool textx_glyph(const font_t *f, uint32_t cp, gfx_xglyph_t *out);
/* Close the glyph file and empty the cache (unmount, sleep, new file).    */
void textx_close(void);

/* ---- generation, during the library update --------------------------- */
bool textx_gen_begin(void);              /* allocates the 8 KB char set    */
void textx_gen_add(const char *utf8);    /* every character in a string    */
/* One slice of work: 1 = done (or nothing to do), 0 = call again,
 * -1 = failed (the old glyph file is kept).                               */
int  textx_gen_step(uint32_t budget_ms);
void textx_gen_end(void);                /* frees the set                  */
uint32_t textx_gen_count(void);          /* glyphs in the file it wrote    */
uint32_t textx_gen_missing(void);        /* characters the pack lacks      */

#endif /* TEXTX_H */
