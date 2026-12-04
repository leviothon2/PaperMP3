/* Host test for the player's panel front-end (drivers/eink.c) on top of the InkBoy driver fork,
 * against the fake SSD1681 in host_port.c. The real gfx.c draws the frames.
 *
 * Checks, after every settled refresh, that each pixel's last drive matches the framebuffer:
 *   boot screen (2.8.0: the register clean refresh), cursor-style updates, a target that changes
 *   mid-burst, system sleep / wake, session renewal at the driver's activation limit, a panel
 *   fault and its recovery (2.8.0: without the factory waveforms), the short booster tail after a
 *   lone update and the power hook (2.8.0-powerlab), and that the OTP-programming command 0x30 is
 *   never sent. 2.9.0: the grayscale drive for album art - lent workspace, switch at the first
 *   refresh with a gray view, plain black/white outside the view, reclaim by the lender and the
 *   way back to the dithered drive. */
#include "eink.h"
#include "gfx.h"
#include "diag.h"
#include "ssd1681_fast.h"
#include "drive_counters.h"
#include "fast_display.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t host_cmds[]; extern unsigned host_ncmds, host_activations, host_hook_calls;
extern int8_t host_drive[]; extern int host_verbose, host_fail_spi, host_busy_missing;
extern int64_t host_now;
volatile uint32_t g_diag_step;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static int mismatches(void)
{
    const uint8_t *fb = eink_framebuffer();
    int bad = 0;
    for (int i = 0; i < 40000; ++i) {
        int black = !(fb[i / 8] & (0x80 >> (i % 8)));
        if (host_drive[i] != (black ? 1 : -1)) bad++;
    }
    return bad;
}

static void screen(int n)
{
    char t[32];
    gfx_clear(GFX_WHITE);
    snprintf(t, sizeof t, "Screen %d", n);
    gfx_text(&font_ui18b, 10, 10 + (n * 13) % 150, t, GFX_BLACK);
    gfx_fill_rect((n * 37) % 150, (n * 53) % 150, 40, 30, n & 1 ? GFX_BLACK : GFX_DARK);
    gfx_invert_rect(0, 20 + (n % 6) * 30, 196, 30);
}

static void settle(void)
{
    unsigned guard = 0;
    while (eink_service() && guard++ < 100) host_now += 1000;
    CHECK(!eink_settling(), "burst never settled");
}

/* 2.9.0: pixels outside the gray view (x0..x1, y0..y1) must match the framebuffer.               */
static int mismatches_outside(int x0, int y0, int w, int h)
{
    const uint8_t *fb = eink_framebuffer();
    int bad = 0;
    for (int i = 0; i < 40000; ++i) {
        int x = i % 200, y = i / 200;
        if (x >= x0 && x < x0 + w && y >= y0 && y < y0 + h) continue;
        int black = !(fb[i / 8] & (0x80 >> (i % 8)));
        if (host_drive[i] != (black ? 1 : -1)) bad++;
    }
    return bad;
}

static void *g_ws; static int lend_n, give_n; static bool lend_ok = true;
static void *lend(size_t need) { lend_n++; if (!lend_ok) return NULL; if (!g_ws) g_ws = malloc(need); return g_ws; }
static void give_back(void) { give_n++; }

static unsigned hook_n;
static void hook(void) { hook_n++; }

/* 2.8.0: power hook - must be balanced and must report "on" before any scan.                    */
static int power_on_n, power_off_n, power_state;
static void power_hook(bool analog)
{
    CHECK(analog != power_state, "power hook repeated state %d", analog);
    power_state = analog;
    if (analog) power_on_n++; else power_off_n++;
}

int main(void)
{
    host_verbose = getenv("V") != NULL;
    eink_set_idle_hook(hook);
    eink_set_power_hook(power_hook);
    eink_init();
    CHECK(!eink_failed(), "init");

    /* boot screen: 2.8.0 = the register clean refresh, which starts the session */
    screen(0);
    unsigned c0 = host_ncmds;
    eink_boot_screen();
    CHECK(mismatches() == 0, "boot screen: %d", mismatches());
    int lut = 0; for (unsigned i = c0; i < host_ncmds; i++) lut += host_cmds[i] == 0x32;
    CHECK(lut > 0, "boot screen did not load the register LUT");
    CHECK(hook_n > 0, "idle hook not called during a refresh");
    CHECK(eink_stats()->sessions == 1, "sessions %u", (unsigned)eink_stats()->sessions);
    CHECK(power_on_n == 1 && power_state == 0, "power hook around the clean refresh");

    /* first menu: a scan burst in the running session */
    screen(1);
    eink_refresh_partial();
    CHECK(power_state == 1, "power hook not on before the first scan");
    settle();
    CHECK(mismatches() == 0, "first partial: %d", mismatches());

    /* cursor steps: each a burst */
    for (int n = 2; n < 12; n++) {
        screen(n);
        unsigned a0 = host_activations;
        eink_refresh_partial();
        /* one scan; the first after a session start also powers the boosters (0xC0) */
        CHECK(host_activations - a0 <= (n == 2 ? 2u : 1u), "partial must return after one scan");
        settle();
        CHECK(mismatches() == 0, "step %d: %d", n, mismatches());
        CHECK(host_activations - a0 <= 11, "step %d took %u scans", n, host_activations - a0);
    }
    /* target replaced mid-burst (key pressed between scans) */
    screen(20); eink_refresh_partial(); eink_service(); eink_service();
    screen(21); eink_refresh_partial(); eink_service();
    screen(22); eink_refresh_partial();
    settle();
    CHECK(mismatches() == 0, "retarget: %d", mismatches());

    /* edge clean-up still settles exactly */
    eink_set_halo(2);
    screen(23); eink_refresh_partial(); settle();
    CHECK(mismatches() == 0, "halo: %d", mismatches());
    eink_set_halo(0);

    /* lighter ink */
    eink_set_ink(5);
    screen(24); unsigned a1 = host_activations; eink_refresh_partial(); settle();
    CHECK(mismatches() == 0, "ink 5: %d", mismatches());
    CHECK(host_activations - a1 <= 7, "ink 5 took %u scans", host_activations - a1);
    eink_set_ink(8);

    /* 2.8.0-powerlab: boosters off 150 ms after a lone update (short tail on), 750 ms otherwise */
    eink_set_short_tail(true);
    screen(30); eink_next_update_short(); eink_refresh_partial();
    while (eink_service()) host_now += 1000;
    CHECK(eink_analog_on() && power_state == 1, "boosters off before the tail");
    host_now += 160000; eink_service();
    CHECK(!eink_analog_on() && power_state == 0, "short tail: boosters still on after 160 ms");
    screen(31); eink_refresh_partial();
    while (eink_service()) host_now += 1000;
    host_now += 160000; eink_service();
    CHECK(eink_analog_on(), "normal tail ended after 160 ms");
    host_now += 700000; eink_service();
    CHECK(!eink_analog_on() && power_state == 0, "normal tail: boosters still on after 860 ms");
    eink_set_short_tail(false);
    screen(32); eink_next_update_short(); eink_refresh_partial();
    while (eink_service()) host_now += 1000;
    host_now += 160000; eink_service();
    CHECK(eink_analog_on(), "short tail used while switched off");
    host_now += 700000; eink_service();
    CHECK(mismatches() == 0, "tail tests image: %d", mismatches());
    CHECK(eink_stats()->sessions == 1, "sessions %u", (unsigned)eink_stats()->sessions);

    /* ---- 2.9.0: grayscale drive ---------------------------------------------------------- */
    {
        static uint8_t pk[136 / 4 * 132];
        static uint8_t art[130 * 130];
        for (int y = 0; y < 130; y++) for (int x = 0; x < 130; x++) art[y * 130 + x] = (uint8_t)(x * 2);
        eink_gray_set_source(lend, give_back);
        unsigned ses = eink_stats()->sessions;
        lend_ok = false;
        eink_gray_enable(true);
        screen(50);
        gfx_gray_view(pk, 32, 23, 136, 132, 35, 24, 130, art);
        eink_gray_view(pk, 32, 23, 136, 132);
        eink_refresh_partial(); settle();
        CHECK(!eink_gray_active() && eink_stats()->sessions == ses, "gray without memory must stay dithered");
        CHECK(mismatches() == 0, "dithered fallback: %d", mismatches());
        lend_ok = true;
        unsigned a0 = host_activations;
        screen(51);
        gfx_gray_view(pk, 32, 23, 136, 132, 35, 24, 130, art);
        eink_refresh_partial(); settle();
        CHECK(eink_gray_active(), "art view did not switch the session to grayscale");
        CHECK(eink_stats()->sessions == ses + 1, "switch is one clean refresh (%u)", (unsigned)(eink_stats()->sessions - ses));
        CHECK(mismatches_outside(32, 23, 136, 132) == 0, "gray session outside the art: %d",
              mismatches_outside(32, 23, 136, 132));
        int touched = 0;
        for (int y = 24; y < 154; y++) for (int x = 35; x < 165; x++) touched += host_drive[y * 200 + x] != 0;
        CHECK(touched > 130 * 130 / 2, "art region not driven (%d)", touched);
        CHECK(host_activations - a0 < 200, "gray settle took %u scans", host_activations - a0);
        /* a menu in the gray session: binary everywhere, no flash */
        eink_gray_view(NULL, 0, 0, 0, 0);
        screen(52); eink_refresh_partial(); settle();
        CHECK(eink_gray_active() && eink_stats()->sessions == ses + 1, "menu left the gray session");
        CHECK(mismatches() == 0, "menu in the gray session: %d", mismatches());
        /* the library takes its arena back: next refresh is a dithered clean refresh */
        eink_gray_reclaim();
        lend_ok = false;                                 /* library busy */
        CHECK(!eink_gray_active(), "reclaim did not end the gray session");
        screen(53);
        gfx_gray_view(pk, 32, 23, 136, 132, 35, 24, 130, art);
        eink_gray_view(pk, 32, 23, 136, 132);
        eink_refresh_partial(); settle();
        CHECK(!eink_gray_active() && eink_stats()->sessions == ses + 2, "after reclaim: dithered session");
        CHECK(mismatches() == 0, "after reclaim: %d", mismatches());
        /* lender free again: back to gray; then the setting off gives the memory back */
        lend_ok = true;
        screen(54); gfx_gray_view(pk, 32, 23, 136, 132, 35, 24, 130, art);
        eink_refresh_partial(); settle();
        CHECK(eink_gray_active(), "gray did not come back");
        int g0 = give_n;
        eink_gray_enable(false);
        CHECK(!eink_gray_active() && give_n == g0 + 1, "setting off: memory not given back");
        eink_gray_view(NULL, 0, 0, 0, 0);
        screen(55); eink_refresh_partial(); settle();
        CHECK(mismatches() == 0, "after gray off: %d", mismatches());
        CHECK(!eink_failed(), "gray tests faulted");
    }

    /* system sleep: white, off; wake: the first refresh starts a new session (clean refresh) */
    gfx_clear(GFX_WHITE); eink_refresh_full();
    CHECK(mismatches() == 0, "white: %d", mismatches());
    eink_power_off();
    CHECK(eink_is_asleep(), "not asleep");
    CHECK(power_state == 0, "power hook left on over power-off");
    host_now += 3600LL * 1000000;
    eink_power_on();
    screen(40); eink_refresh_partial();
    CHECK(mismatches() == 0, "wake refresh: %d", mismatches());
    settle();
    CHECK(mismatches() == 0, "wake session: %d", mismatches());

    /* session renewal: far more scans than the driver allows per power-on */
    unsigned s0 = eink_stats()->sessions;
    for (int n = 0; n < 700 && !eink_failed(); n++) {
        screen(100 + n);
        if (eink_clean_due()) eink_refresh_full(); else eink_refresh_partial();
        settle();
        if (mismatches()) { CHECK(0, "long run step %d: %d", n, mismatches()); break; }
        CHECK(eink_stats()->scans < SSD1681_MAX_UPDATES, "activation limit reached");
    }
    CHECK(!eink_failed(), "long run faulted");
    CHECK(eink_stats()->sessions > s0 + 1, "session never renewed (%u)", (unsigned)eink_stats()->sessions);
    /* ... and without the UI's help (eink_clean_due ignored) */
    for (int n = 0; n < 700 && !eink_failed(); n++) {
        screen(900 + n); eink_refresh_partial(); settle();
        if (mismatches()) { CHECK(0, "unassisted step %d: %d", n, mismatches()); break; }
    }
    CHECK(!eink_failed(), "unassisted long run faulted");

    /* panel fault: BUSY never answers -> closed, retried from a reset, recovered */
    host_busy_missing = 1;
    screen(70); eink_refresh_partial();
    CHECK(eink_failed(), "fault not latched");
    unsigned f0 = eink_stats()->faults;
    eink_service();
    CHECK(eink_failed(), "retried too early");
    host_now += 3100000; eink_service();                     /* try 1: still dead */
    host_now += 3100000; eink_service();                     /* try 2: still dead */
    CHECK(eink_failed() && eink_wants_rail_cycle(), "rail cycle not requested after two tries");
    CHECK(eink_stats()->faults > f0, "faults not counted");
    host_busy_missing = 0;
    eink_power_off(); eink_power_on(); eink_rail_cycled();   /* what power_panel_service() does */
    CHECK(!eink_wants_rail_cycle(), "second rail cycle requested for the same fault");
    eink_service();
    CHECK(!eink_failed(), "not recovered after the rail cycle");
    CHECK(mismatches() == 0, "recovered image: %d", mismatches());
    settle();
    screen(71); eink_refresh_partial(); settle();
    CHECK(mismatches() == 0, "after recovery: %d", mismatches());

    /* SPI error path */
    host_fail_spi = 1;
    screen(72); eink_refresh_partial();
    CHECK(eink_failed(), "SPI fault not latched");
    host_fail_spi = 0;
    host_now += 3100000; eink_service();
    CHECK(!eink_failed(), "not recovered from the SPI fault");
    settle();
    CHECK(mismatches() == 0, "after SPI recovery: %d", mismatches());

    for (unsigned i = 0; i < host_ncmds && i < 200000; ++i) CHECK(host_cmds[i] != 0x30, "OTP program command sent");
    for (unsigned i = 0; i < host_ncmds && i < 200000; ++i) CHECK(host_cmds[i] != 0x1a, "temperature write (OTP path) sent");
    CHECK(power_on_n == power_off_n + power_state, "power hook unbalanced: %d on, %d off", power_on_n, power_off_n);
    printf("activations %u, sessions %u, faults %u, hook calls %u\n", host_activations,
           (unsigned)eink_stats()->sessions, (unsigned)eink_stats()->faults, hook_n);
    printf(fails ? "EINK HOST TEST FAILED (%d)\n" : "EINK HOST TEST PASSED\n", fails);
    return fails != 0;
}
