/* Host test for app/imgdec.c (2.9.1): every fixture from gen_imgdec_fixtures.py (baseline JPEG in
 * 4:2:0 / 4:2:2 / 4:4:4 with restart markers / grayscale / 1500 px, progressive at each scale
 * the decoder picks, PNG in every colour type incl. palette+tRNS, 16-bit, alpha, 1-bit and Adam7)
 * is decoded through the same box filter as the art cache and compared with Pillow's full decode.
 * Also: truncated and corrupt files must fail cleanly, and every allocation must be freed. */
#include "imgdec.h"
#include "imgdec_fixtures.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A 136
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static const uint8_t *g_src; static uint32_t g_len, g_pos;
static bool rd(void *ctx, uint8_t *b, uint32_t n, uint32_t *got)
{
    (void)ctx;
    if (n > g_len - g_pos) n = g_len - g_pos;
    memcpy(b, g_src + g_pos, n); g_pos += n; *got = n;
    return true;
}

static uint32_t acc[A * A]; static uint16_t cx[A], cy[A]; static int W, H, rows;
static void span(int i, int n, int *a, int *b) { *a = i * A / n; *b = (i + 1) * A / n; if (*b <= *a) *b = *a + 1; }
static bool begin(void *u, int w, int h)
{
    (void)u; W = w; H = h; rows = 0;
    memset(acc, 0, sizeof acc); memset(cx, 0, sizeof cx); memset(cy, 0, sizeof cy);
    int a, b;
    for (int x = 0; x < w; x++) { span(x, w, &a, &b); while (a < b) cx[a++]++; }
    for (int y = 0; y < h; y++) { span(y, h, &a, &b); while (a < b) cy[a++]++; }
    return true;
}
static void row(void *u, int y, int x0, int dx, const uint8_t *g, int n)
{
    (void)u; rows++;
    int ya, yb; span(y, H, &ya, &yb);
    for (int ty = ya; ty < yb; ty++)
        for (int i = 0, x = x0; i < n && x < W; i++, x += dx) {
            int xa, xb; span(x, W, &xa, &xb);
            while (xa < xb) acc[ty * A + xa++] += g[i];
        }
}
static int live; static size_t peak, cur;
static void *al(size_t n) { live++; cur += n; if (cur > peak) peak = cur; size_t *p = malloc(n + 16); p[0] = n; return p + 2; }
static void fr(void *p) { if (!p) return; live--; size_t *q = (size_t *)p - 2; cur -= q[0]; free(q); }
static int yields; static void yld(void) { yields++; }

static const imgdec_io_t io = { rd, NULL, begin, row, NULL, al, fr, yld, A, 96u * 1024u };

static bool run(const uint8_t *d, uint32_t n)
{
    g_src = d; g_len = n; g_pos = 0;
    return n > 1 && d[0] == 0x89 ? imgdec_png(&io) : imgdec_jpeg(&io);
}

int main(void)
{
    for (unsigned f = 0; f < sizeof k_fx / sizeof k_fx[0]; f++) {
        live = 0; peak = cur = 0;
        bool ok = run(k_fx[f].data, k_fx[f].len);
        CHECK(ok, "%s: decode failed", k_fx[f].name);
        CHECK(live == 0, "%s: %d allocations leaked", k_fx[f].name, live);
        if (!ok) continue;
        long sum = 0; int worst = 0, over = 0;
        for (int i = 0; i < A * A; i++) {
            int got = (int)(acc[i] / ((uint32_t)cx[i % A] * cy[i / A]));
            int e = abs(got - k_fx[f].want[i]);
            sum += e; if (e > worst) worst = e; if (e > 40) over++;
        }
        double mean = (double)sum / (A * A);
        printf("  %-22s %4dx%-4d mean err %5.2f  max %3d  >40: %4d  peak heap %6zu\n",
               k_fx[f].name, W, H, mean, worst, over, peak);
        CHECK(mean < 2.0, "%s: mean error %.2f", k_fx[f].name, mean);
        CHECK(over < A * A / 100, "%s: %d pixels off by more than 40", k_fx[f].name, over);
        CHECK(peak <= 160u * 1024u, "%s: heap peak %zu", k_fx[f].name, peak);

        /* truncated to half, and with a corrupted middle: no crash, no leak */
        live = 0;
        (void)run(k_fx[f].data, k_fx[f].len / 2);
        CHECK(live == 0, "%s truncated: %d leaked", k_fx[f].name, live);
        static uint8_t bad[3000000];
        memcpy(bad, k_fx[f].data, k_fx[f].len);
        for (unsigned i = k_fx[f].len / 3; i < k_fx[f].len / 3 + 64 && i < k_fx[f].len; i++) bad[i] ^= 0x5A;
        live = 0;
        (void)run(bad, k_fx[f].len);
        CHECK(live == 0, "%s corrupt: %d leaked", k_fx[f].name, live);
    }
    static const uint8_t junk[] = { 0xFF, 0xD8, 0xFF, 0xC2, 0x00, 0x03 };
    CHECK(!run(junk, sizeof junk), "junk accepted");
    CHECK(yields > 0, "yield hook never called");
    printf(fails ? "IMGDEC HOST TEST FAILED (%d)\n" : "IMGDEC HOST TEST PASSED\n", fails);
    return fails != 0;
}
