/**
 * @file    imgdec.h
 * @brief   Cover-art decoders for the library's art pass (2.9.1): PNG and
 *          JPEG (baseline and progressive). Replaces picojpeg.
 *
 * Both deliver 8-bit luminance rows to the caller (the art cache's box
 * filter), never a whole image:
 *
 *   PNG   all colour types and bit depths, PLTE + tRNS, alpha composited
 *         over white, Adam7 interlacing. Streaming inflate with a 32 KB
 *         window and two filter rows (rows up to 24 KB).
 *   JPEG  baseline and progressive Huffman, any sampling, 1-4 components
 *         (only the luminance channel is used), restart markers. The image
 *         is decoded at the smallest of 1/8, 1/4, 1/2 or full scale that
 *         still gives `target` pixels: a scaled IDCT of the low-frequency
 *         coefficients, like libjpeg's DCT scaling. Progressive files keep
 *         those coefficients of the luminance channel only (at most
 *         `budget` bytes, else a smaller scale; 1/8 needs none) and use the
 *         first pass of each band: refinement scans add precision that a
 *         130-pixel gray cover cannot show, and are skipped.
 *
 * Working memory comes from io->alloc (the heap is free during a library
 * update: playback is parked). Nothing here is used at playback.
 */
#ifndef IMGDEC_H
#define IMGDEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    /* Sequential read of the source; false or *got == 0 = end.           */
    bool (*read)(void *ctx, uint8_t *buf, uint32_t n, uint32_t *got);
    void *ctx;
    /* Output size (decoded samples), then rows: n gray samples for image
     * row y at x = x0, x0 + dx, ... (dx > 1 only for interlaced PNG).    */
    bool (*begin)(void *u, int w, int h);
    void (*row)(void *u, int y, int x0, int dx, const uint8_t *g, int n);
    void *u;
    void *(*alloc)(size_t n);
    void  (*release)(void *p);
    void  (*yield)(void);     /* called every few ms of work; may be NULL */
    int    target;            /* output size wanted (art side)           */
    size_t budget;            /* max coefficient memory (progressive)    */
} imgdec_io_t;

bool imgdec_png(const imgdec_io_t *io);
bool imgdec_jpeg(const imgdec_io_t *io);

#endif /* IMGDEC_H */
