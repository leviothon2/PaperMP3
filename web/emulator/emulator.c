/* PaperMP3 in the browser: the firmware's own interface (app/ui.c), renderer, fonts, button timing, EQ and podcast
 * speed code, compiled to WebAssembly. Everything below stands in for the hardware and the SD card.
 * Adapted from OpenToInnovate/PaperMP3 (MIT). The demo library, its music and the podcasts are made up. */
#include "app/ui.h"
#include "app/player.h"
#include "app/playlist.h"
#include "app/library.h"
#include "app/podcast.h"
#include "app/settings.h"
#include "app/usb_app.h"
#include "app/power.h"
#include "app/fuelgauge.h"
#include "app/fwupdate.h"
#include "app/powerlab.h"
#include "app/artcache.h"
#include "Core/Inc/clock.h"
#include "Core/Inc/diag.h"
#include "drivers/buttons.h"
#include "drivers/eink.h"
#include "drivers/gfx.h"
#include "drivers/npm1300.h"
#include "drivers/cs43131.h"
#include "audio/audio_pipeline.h"
#include "audio/eq.h"
#include "audio/timestretch.h"
#include "board.h"
#include "stm32u5xx_hal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define EMU_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define EMU_EXPORT
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- time & virtual GPIO ------------------------------------------------- */

static uint32_t s_tick = 1000u;
static bool     s_btn_down[BTN_COUNT];
static bool     s_reboot_pending;
static bool     s_booted;
static uint32_t s_splash_until;

volatile uint32_t g_diag_step;

uint32_t HAL_GetTick(void) { return s_tick; }

int HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    int id = -1;
    if (port == BTN_SW1_PORT && pin == BTN_SW1_PIN) id = BTN_SW1;
    else if (port == BTN_SW2_PORT && pin == BTN_SW2_PIN) id = BTN_SW2;
    else if (port == BTN_SW3_PORT && pin == BTN_SW3_PIN) id = BTN_SW3;
    else if (port == BTN_SW4_PORT && pin == BTN_SW4_PIN) id = BTN_SW4;
    else if (port == BTN_SW5_PORT && pin == BTN_SW5_PIN) id = BTN_SW5;
    if (id < 0) return GPIO_PIN_SET;
    return s_btn_down[id] ? GPIO_PIN_RESET : GPIO_PIN_SET;   /* active low */
}

void NVIC_SystemReset(void) { s_reboot_pending = true; }

/* ---- panel mock ---------------------------------------------------------- */

static uint8_t        s_fb[5000];
static uint8_t        s_rgba[200 * 200 * 4];
static unsigned       s_n_full, s_n_partial;
static int            s_refresh_flags;          /* bit0 = partial, bit1 = full */
static const uint8_t *s_g_pk;
static int            s_g_x, s_g_y, s_g_w, s_g_h;
static bool           s_g_on = true;
static bool           s_eink_asleep;
static eink_stats_t   s_eink_st = { 0, 0, 18, 1240, 0, 0 };

uint8_t *eink_framebuffer(void) { return s_fb; }
static void note_full(void)
{
    s_n_full++;
    s_eink_st.scans++;
    s_eink_st.since_clean = 0;
    s_eink_st.last_full_ms = 1240;
    s_eink_asleep = false;
    s_refresh_flags |= 2;
}
static void note_partial(void)
{
    s_n_partial++;
    s_eink_st.scans++;
    s_eink_st.since_clean++;
    s_eink_st.last_busy_ms = 18;
    s_eink_asleep = false;
    s_refresh_flags |= 1;
}
void eink_refresh_full(void)         { note_full(); }
void eink_refresh_full_fast(void)    { note_full(); }
void eink_boot_screen(void)          { note_full(); }
void eink_refresh_partial(void)      { note_partial(); }
void eink_refresh_partial_clean(void){ note_partial(); }
void eink_refresh_partial_area(int x, int y, int w, int h)
{
    (void)x; (void)y; (void)w; (void)h;
    note_partial();
}
bool eink_service(void)              { return false; }
bool eink_settling(void)             { return false; }
void eink_settle(void)               {}
void eink_sleep(void)                { s_eink_asleep = true; }
bool eink_is_asleep(void)            { return s_eink_asleep; }
void eink_power_off(void)            { s_eink_asleep = true; }
void eink_power_on(void)             { s_eink_asleep = false; }
void eink_next_update_short(void)    {}
void eink_set_ink(uint8_t p)         { (void)p; }
void eink_set_halo(uint8_t r)        { (void)r; }
void eink_set_spi_fast(bool on)      { (void)on; }
bool eink_clean_due(void)            { return false; }
bool eink_failed(void)               { return false; }
const eink_stats_t *eink_stats(void) { return &s_eink_st; }
void eink_gray_view(const uint8_t *p, uint8_t x, uint8_t y, uint8_t w, uint8_t h)
{
    s_g_pk = p; s_g_x = x; s_g_y = y; s_g_w = w; s_g_h = h;
}
void eink_gray_enable(bool on)       { s_g_on = on; }
bool eink_gray_active(void)          { return s_g_on && s_g_pk != NULL; }

/* ---- settings & CS43131 mock --------------------------------------------- */

static settings_t s_cfg;
static bool       s_nofs;
static uint32_t   s_nofs_seq;
static uint32_t   s_mount_seq = 1;
static bool       s_cs_hv;
#ifdef CS43131_HAS_FILTER
static cs_filter_t s_cs_filter;
static const char *const k_filt_name[CS_FILT_COUNT] = { "Fast", "Fast linear", "Slow", "Slow linear", "NOS" };
#endif
static const uint16_t k_speeds[SETTINGS_SPEED_COUNT] = { 80, 100, 105, 115, 120, 150, 175, 200 };

static void reset_cfg(void)
{
    memset(&s_cfg, 0, sizeof s_cfg);
    s_cfg.volume        = 56;
    s_cfg.anim_speed    = 1;
    s_cfg.album_art     = true;
    s_cfg.art_gray      = true;
    s_cfg.sleep_timeout = 2;
    s_cfg.charge_ma     = BATT_CHARGE_MA_DEFAULT;
    s_cfg.gapless       = true;
    s_cfg.batt_mah      = 700;
    s_cfg.ink           = 8;
    s_cfg.spi_fast      = true;
    s_cfg.hp_detect     = true;
    s_cfg.pod_speed     = 1; /* 1.0x */
    s_cfg.timer_min     = 20;
    s_cfg.timer_fade_s  = 30;
    s_cfg.sw1_double    = true;
    s_cfg.long_ms       = 700;
    s_cfg.sd_clock_div  = 2;
    s_cfg.sd_4bit       = true;
    s_cfg.lab_mask      = PL_MASK_DEFAULT;
    s_cfg.pl_pause      = 1;
    s_cfg.pl_progress   = 2;
    s_cfg.pl_batt       = 3;
    s_cfg.pl_tick       = 1;
}

settings_t *settings_get(void)           { return &s_cfg; }
void settings_save(void)                 {}
void settings_flush(void)                {}
bool settings_mounted(void)              { return !s_nofs; }
uint32_t settings_mount_seq(void)        { return s_mount_seq; }
bool settings_card_unformatted(void)     { return s_nofs; }
uint32_t settings_nofs_seq(void)         { return s_nofs_seq; }
bool settings_format_card(void)          { s_nofs = false; s_mount_seq++; return true; }
const int8_t *settings_eq_gains(void)
{
    const int8_t *g = eq_preset_gains(s_cfg.eq_preset);
    return g ? g : s_cfg.eq_custom;
}
void settings_apply_eq(void)
{
    s_cfg.eq_on = s_cfg.eq_preset != 0;
    eq_configure(s_cfg.eq_on, settings_eq_gains());
}
void settings_apply_input(void)
{
    btn_timing_t t = BTN_TIMING_DEFAULT;
    t.long_ms      = s_cfg.long_ms;
    t.sw1_double   = s_cfg.sw1_double;
    t.nav_on_press = s_cfg.nav_on_press;
    buttons_set_timing(&t);
}
void settings_apply_display(void)
{
    eink_gray_enable(s_cfg.art_gray);
}
void settings_sd_status(char *b, unsigned n)
{
    snprintf(b, n, s_nofs ? "SD: no FAT/exFAT" : "SD ok, 12 MHz 4-bit");
}
uint16_t settings_speed_x100(uint8_t i)
{
    return k_speeds[i < SETTINGS_SPEED_COUNT ? i : 1];
}

void cs43131_set_hv(bool on)             { s_cs_hv = on; }
bool cs43131_hv(void)                    { return s_cs_hv; }
bool cs43131_clocks_on(void)             { return true; }
#ifdef CS43131_HAS_FILTER
void cs43131_set_filter(cs_filter_t f)   { if ((unsigned)f < CS_FILT_COUNT) s_cs_filter = f; }
cs_filter_t cs43131_filter(void)         { return s_cs_filter; }
const char *cs43131_filter_name(cs_filter_t f) { return (unsigned)f < CS_FILT_COUNT ? k_filt_name[f] : "?"; }
#endif

/* ---- power lab mock ------------------------------------------------------ */

static uint16_t   s_quar;
static pl_stats_t s_lab_st = {
    .window_t0 = 0, .ls_n = 412, .ls_ms = 81000, .ls_max_ms = 1000,
    .wake_btn = 37, .wake_rtc = 360, .wake_codec = 1,
    .clk_switches = 14, .boost_ms = 9000, .pwm_ms = 4200, .pwm_switches = 80,
    .hsi48_ms = 900, .hsi48_starts = 22, .panel_analog_ms = 3100,
    .codec_stby_n = 3, .dma_xfers = 640
};
static const char *const k_pl_names[PL_COUNT] = {
    "Sleep between keys", "Codec standby", "BUCK1 PWM on demand",
    "PWM off in playback", "Cruise clock", "Sleep in waits",
    "Panel DMA", "HSI48 on demand", "Short booster tail"
};
bool pl_on(pl_feature_t f)              { return (s_cfg.lab_mask & (1u << f)) && !(s_quar & (1u << f)); }
const char *pl_name(pl_feature_t f)     { return (unsigned)f < PL_COUNT ? k_pl_names[f] : "?"; }
uint16_t pl_quarantined(void)           { return s_quar; }
void pl_clear_quarantine(void)          { s_quar = 0; }
void pl_quarantine(pl_feature_t f)      { s_quar |= (uint16_t)(1u << f); }
uint32_t pl_pause_off_ms(void)          { static const uint16_t k[] = { 3, 5, 10, 30 }; return k[s_cfg.pl_pause & 3] * 1000u; }
uint32_t pl_progress_ms(void)           { static const uint8_t k[] = { 5, 8, 10 }; return k[s_cfg.pl_progress % 3] * 1000u; }
uint32_t pl_batt_poll_ms(void)          { static const uint8_t k[] = { 1, 5, 10, 30 }; return k[s_cfg.pl_batt & 3] * 1000u; }
uint32_t pl_lsleep_tick_ms(void)        { static const uint16_t k[] = { 250, 1000, 5000 }; return k[s_cfg.pl_tick % 3]; }
const char *pl_param_text(int w, char *b, int n)
{
    switch (w) {
    case PLP_PAUSE:    snprintf(b, n, "%u s", (unsigned)(pl_pause_off_ms() / 1000)); break;
    case PLP_PROGRESS: snprintf(b, n, "%u s", (unsigned)(pl_progress_ms() / 1000)); break;
    case PLP_BATT:     snprintf(b, n, "%u s", (unsigned)(pl_batt_poll_ms() / 1000)); break;
    case PLP_TICK:     snprintf(b, n, "%u ms", (unsigned)pl_lsleep_tick_ms()); break;
    default:           snprintf(b, n, "%s", s_cfg.pl_cruise ? "AHB /4" : "48 MHz"); break;
    }
    return b;
}
void pl_param_next(int w)
{
    if (w == PLP_PAUSE)    s_cfg.pl_pause    = (uint8_t)((s_cfg.pl_pause + 1) % 4);
    if (w == PLP_PROGRESS) s_cfg.pl_progress = (uint8_t)((s_cfg.pl_progress + 1) % 3);
    if (w == PLP_BATT)     s_cfg.pl_batt     = (uint8_t)((s_cfg.pl_batt + 1) % 4);
    if (w == PLP_TICK)     s_cfg.pl_tick     = (uint8_t)((s_cfg.pl_tick + 1) % 3);
    if (w == PLP_CRUISE)   s_cfg.pl_cruise   = (uint8_t)((s_cfg.pl_cruise + 1) % 2);
}
void pl_event(pl_event_t e, uint16_t a) { (void)e; (void)a; }
pl_stats_t *pl_stats(void)              { s_lab_st.window_t0 = s_tick > 100000u ? s_tick - 100000u : 0; return &s_lab_st; }
void pl_stats_reset(void)               {}
void pl_stats_flush(void)               {}
void pl_write_row_now(void)             {}
void pl_features_changed(void)          {}
clk_mode_t clk_mode(void)               { return CLK_CRUISE; }

/* ---- library / playlists / podcasts mock --------------------------------- */

typedef struct { const char *name; uint8_t album0, albums; } demo_artist_t;
typedef struct { const char *name; uint8_t track0, tracks; } demo_album_t;
typedef struct { const char *title; uint8_t album; uint16_t len_s; } demo_track_t;
static const demo_artist_t k_artists[] = {
    { "Harbour Static", 0, 2 }, { "Mira Vale", 2, 1 }, { "Night Ferry Club", 3, 1 }, { "Solder & Pine", 4, 1 },
};
/* in artist order, as in the real index */
static const demo_album_t k_albums[] = {
    { "Breakwater", 0, 3 }, { "Low Tide Radio", 3, 4 }, { "Paper Weather", 7, 4 },
    { "Last Departure", 11, 4 }, { "Reflow", 15, 3 },
};
static const demo_track_t k_tracks[] = {
    { "Groyne", 0, 128 }, { "Salt Lines", 0, 143 }, { "Undertow", 0, 156 },
    { "Channel 16", 1, 131 }, { "Slack Water", 1, 118 }, { "Buoy Lights", 1, 149 }, { "Signal Fades", 1, 162 },
    { "First Snow, Second Draft", 2, 137 }, { "Fold Along the Line", 2, 124 }, { "Grey Scale", 2, 141 }, { "Ink Dries Slowly", 2, 158 },
    { "Gate Closing", 3, 126 }, { "Car Deck", 3, 133 }, { "Midnight Crossing", 3, 171 }, { "Duty Free", 3, 119 },
    { "Cold Joint", 4, 122 }, { "Flux", 4, 134 }, { "Tombstone", 4, 147 },
};
#define N(a) (sizeof(a) / sizeof((a)[0]))
#define N_TRACKS N(k_tracks)
static uint8_t k_song_az[N_TRACKS];
static void sort_songs(void)
{
    for (unsigned i = 0; i < N_TRACKS; i++) {
        unsigned j = i;
        while (j && strcmp(k_tracks[k_song_az[j - 1]].title, k_tracks[i].title) > 0) { k_song_az[j] = k_song_az[j - 1]; j--; }
        k_song_az[j] = (uint8_t)i;
    }
}
static unsigned artist_of(unsigned album)
{
    unsigned a = 0;
    while (a + 1 < N(k_artists) && album >= k_artists[a + 1].album0) a++;
    return a;
}

static bool         s_lib_wants, s_lib_busy, s_lib_excl;
static uint32_t     s_lib_sim_done, s_lib_sim_accum;
static bool         s_rep_pending, s_rep_acked;
static lib_report_t s_rep;

void library_request(void) {}
void library_rebuild(void)
{
    s_lib_wants = true;
    s_lib_busy  = true;
    s_lib_sim_done = 0;
    s_lib_sim_accum = 0;
}
lib_state_t library_state(void)         { return s_lib_busy ? LIB_BUILDING : LIB_READY; }
bool library_ready(void)                { return !s_lib_busy; }
uint8_t library_progress(void)          { return (uint8_t)(s_lib_sim_done * 100u / 120u); }
uint32_t library_sig(void)              { return 0x1234u; }
uint32_t library_track_count(void)      { return N_TRACKS; }
uint32_t library_artist_count(void)     { return N(k_artists); }
uint32_t library_album_count(void)      { return N(k_albums); }
bool library_artist(uint32_t i, lib_artist_t *o)
{
    if (i >= N(k_artists)) return false;
    memset(o, 0, sizeof *o);
    const demo_artist_t *a = &k_artists[i];
    snprintf(o->name, sizeof o->name, "%s", a->name);
    o->first_album = a->album0; o->n_albums = a->albums;
    o->first_track = k_albums[a->album0].track0;
    for (unsigned k = 0; k < a->albums; k++) o->n_tracks += k_albums[a->album0 + k].tracks;
    return true;
}
bool library_album(uint32_t i, lib_album_t *o)
{
    if (i >= N(k_albums)) return false;
    memset(o, 0, sizeof *o);
    snprintf(o->name, sizeof o->name, "%s", k_albums[i].name);
    o->first_track = k_albums[i].track0; o->n_tracks = k_albums[i].tracks;
    return true;
}
bool library_album_az(uint32_t p, uint32_t *a)
{
    static const uint8_t az[N(k_albums)] = { 0, 3, 1, 2, 4 };
    if (p >= N(k_albums)) return false;
    *a = az[p];
    return true;
}
bool library_song_az(uint32_t p, uint32_t *t) { if (p >= N_TRACKS) return false; *t = k_song_az[p]; return true; }
bool library_track(uint32_t i, lib_track_t *o)
{
    if (i >= N_TRACKS) return false;
    memset(o, 0, sizeof *o);
    snprintf(o->title, sizeof o->title, "%s", k_tracks[i].title);
    o->trackno = (uint16_t)(i - k_albums[k_tracks[i].album].track0 + 1);
    return true;
}
bool library_title_for_path(const char *p, char *t, uint32_t l)
{
    unsigned i;
    if (sscanf(p, "0:/Music/%u.flac", &i) != 1 || i >= N_TRACKS) return false;
    snprintf(t, l, "%s", k_tracks[i].title);
    return true;
}
bool library_busy(void)                 { return s_lib_busy; }
bool library_wants_exclusive(void)      { return s_lib_wants && !s_lib_excl; }
void library_exclusive(bool on)         { s_lib_excl = on; }
void library_build_info(lib_build_info_t *b)
{
    b->phase   = s_lib_sim_done < 40 ? LIB_PHASE_SONGS : LIB_PHASE_ART;
    b->done    = s_lib_sim_done;
    b->total   = 120;
    b->skipped = s_lib_sim_done > 80 ? 1 : 0;
}
void library_art_recheck(void)          {}
bool library_report(lib_report_t *o)    { *o = s_rep; return s_rep_pending || s_rep_acked; }
bool library_report_pending(void)       { return s_rep_pending; }
void library_report_ack(void)           { s_rep_pending = false; s_rep_acked = true; }
uint32_t library_problem_count(void)    { return 6; }
bool library_problem(uint32_t n, char *w, uint32_t wl, char *p, uint32_t pl)
{
    static const char *const r[] = {
        "Apple Lossless", "Fragmented M4A", "Too big for memory",
        "Path too long", "Apple Lossless", "HE-AAC (untested, plays)"
    };
    static const char *const f[] = {
        "01 Hikari.m4a", "Track 07 (YouTube).m4a", "Live 2003 (192k).flac",
        "A very long file name that the scan could not fit.m4a",
        "02 Automatic.m4a", "Radio edit.m4a"
    };
    if (n >= 6) return false;
    snprintf(w, wl, "%s", r[n]);
    snprintf(p, pl, "/Music/%s", f[n]);
    return true;
}
const char *library_reason_text(unsigned r)
{
    static const char *const t[] = {
        "Apple Lossless", "Copy-protected", "Fragmented M4A", "Over 2 channels",
        "Unsupported codec", "DSD256", "Too big for memory", "Damaged file"
    };
    return r < 8 ? t[r] : "?";
}
const artcache_stats_t *artcache_stats(void)
{
    static artcache_stats_t s = { 212, 3, 0, 840, 9 };
    return &s;
}

static const char *const k_lists[] = { "Evening", "Focus", "Gym", "Road trip" };
uint32_t playlist_enumerate(playlist_desc_t *o, uint32_t max)
{
    uint32_t n = 0;
    for (; n < N(k_lists) && n < max; n++) {
        snprintf(o[n].name, PL_NAME_MAX, "%s", k_lists[n]);
        snprintf(o[n].file, PL_NAME_MAX, "%s.m3u", k_lists[n]);
    }
    return n;
}
bool playlist_scan_needed(void)         { return false; }
static const uint8_t k_list_tracks[4][10] = {
    { 4, 10, 6, 0, 9, 13 }, { 9, 3, 7, 1, 5, 10, 8, 2 }, { 16, 12, 15, 11, 14, 17 }, { 13, 5, 11, 8, 14, 1, 3, 12, 6 },
};
static const uint8_t k_list_n[4] = { 6, 8, 6, 9 };
static int s_browse_list;
static int list_index(const char *f)
{
    for (unsigned i = 0; i < N(k_lists); i++) if (f && !strncmp(f, k_lists[i], strlen(k_lists[i]))) return (int)i;
    return -1;
}
uint32_t playlist_browse_open(const char *f) { s_browse_list = list_index(f); return s_browse_list < 0 ? 0 : k_list_n[s_browse_list]; }
void playlist_browse_close(void)        {}
uint32_t playlist_browse_count(void)    { return s_browse_list < 0 ? 0 : k_list_n[s_browse_list]; }
bool playlist_browse_entry(uint32_t n, char *p, uint32_t l)
{
    if (n >= playlist_browse_count()) return false;
    snprintf(p, l, "0:/Music/%u.flac", k_list_tracks[s_browse_list][n]);
    return true;
}

static const char *const k_pods[] = {
    "Bits of History 88 - The Telegraph",
    "Cheap Chips 41",
    "The Long Commute 7 - A Three Hour Special",
    "The Workshop Hour 212 - Hot Air",
    "Tide Tables 19"
};
static uint32_t s_n_pods = N(k_pods);
uint32_t podcast_refresh(void)          { return s_n_pods; }
bool podcast_entry(uint32_t n, char *p, uint32_t l)
{
    if (n >= s_n_pods) return false;
    snprintf(p, l, "0:/Podcasts/%s.mp3", k_pods[n]);
    return true;
}
void podcast_name(const char *path, char *buf, uint32_t len)
{
    const char *b = strrchr(path, '/');
    snprintf(buf, len, "%s", b ? b + 1 : path);
    char *d = strrchr(buf, '.');
    if (d) *d = 0;
}
void podcast_progress(const char *path, pod_progress_t *o)
{
    *o = (pod_progress_t){ POD_NEW, 0, 0 };
    if (strstr(path, "Bits"))     *o = (pod_progress_t){ POD_DONE, 0, 2400000 };
    if (strstr(path, "Long"))     *o = (pod_progress_t){ POD_STARTED, 3600000, 10980000 };
    if (strstr(path, "Workshop")) *o = (pod_progress_t){ POD_STARTED, 700000, 2260000 };
}

/* ---- player mock --------------------------------------------------------- */

static player_state_t s_pstate = PLAYER_STOPPED;
static track_tags_t   s_ptags;
static uint8_t        s_part[ART_SIZE * ART_SIZE];
static bool           s_has_art = true, s_shuf, s_pod, s_file_list;
static uint32_t       s_art_key, s_pseq, s_tseq, s_pos, s_len = 247000, s_track, s_count = 12;
static uint32_t       s_pos_frac_ms;
static uint8_t        s_queue[N_TRACKS];
static player_err_t   s_perr;
static uint8_t        s_timer;
static uint32_t       s_timer_rem_ms;
static char           s_plist[64];
static bool           s_hp_in = true;
static uint32_t       s_sample_rate = 48000u;
static char           s_fmt_label[24] = "FLAC 96k";
static bool           s_custom_track;
static char           s_custom_title[96], s_custom_artist[64], s_custom_album[64];
static uint32_t       s_custom_len_ms, s_custom_rate;

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static double edge(double d, double w) { return clamp01(.5 - d / w); }          /* 1 inside, 0 outside */
static void make_art(uint32_t album)
{
    for (int py = 0; py < ART_SIZE; py++)
        for (int px = 0; px < ART_SIZE; px++) {
            double x = (px + .5) / ART_SIZE, y = (py + .5) / ART_SIZE, v = 0;
            switch (album) {
            case 0:                                     /* Breakwater: posts in a flat sea */
                v = y < .46 ? .95 - .45 * y : .62 - .5 * (y - .46) + .06 * sin(y * 190 + 5 * sin(x * 7));
                for (int k = 0; k < 6; k++) {
                    double c = .12 + k * .145, top = .30 + k * .035;
                    v *= 1 - .92 * edge(fabs(x - c) - (.030 - k * .003), .012) * (y > top && y < .52 + k * .055);
                }
                break;
            case 1: {                                   /* Low Tide Radio: rings from a mast */
                double d = hypot(x - .5, y - .62);
                v = .16 + .1 * y + .62 * pow(.5 + .5 * cos(d * 62), 6) * clamp01(1.15 - d * 1.5) * (y < .62);
                v += edge(fabs(x - .5) - .008, .01) * (y > .3 && y < .8) * .9 + edge(fabs(y - .8) - .006, .008) * .5;
                break;
            }
            case 2: {                                   /* Paper Weather: folded sheets */
                v = .93;
                for (int k = 0; k < 5; k++) {
                    double yy = .18 + k * .17 + .13 * fabs(fmod(x * 2.5 + k * .37, 1) - .5);
                    if (y > yy) v = .84 - k * .165 + .22 * (fmod(x * 2.5 + k * .37, 1) > .5);
                }
                break;
            }
            case 3: {                                   /* Last Departure: moon over a wake */
                v = .10 + .22 * y;
                v += .85 * edge(hypot(x - .66, y - .30) - .145, .012);
                if (y > .60) v = .12 + .7 * edge(fabs(x - .66) - (.02 + (y - .6) * .55), .10) * (.45 + .55 * (sin(y * 170) > -.1));
                double h = y - .565; if (h > 0 && h < .035 && x > .12 && x < .42) v = .02;
                if (y > .525 && y < .57 && x > .19 && x < .33) v = fmod(x * 40, 1) > .5 ? .9 : .02;
                break;
            }
            case 4: {                                   /* Reflow: traces and pads */
                v = .12;
                for (int k = 0; k < 7; k++) {
                    double o = .10 + k * .062, d = x < .5 ? y - (o + .22) : x < .72 ? y - (o + .22 + (x - .5)) : y - (o + .44);
                    v += .55 * edge(fabs(d) - .010, .010);
                    v += .85 * edge(hypot(x - .12 - (k % 2) * .07, y - (o + .22)) - .021, .01);
                }
                break;
            }
            default: {                                  /* the visitor's own file */
                double d = hypot(x - .5, y - .5);
                v = .2 + .5 * edge(d - .40, .01) - .55 * edge(d - .13, .01) + .7 * edge(d - .035, .01) + .05 * sin(d * 300) * (d < .4 && d > .13);
            } }
            s_part[py * ART_SIZE + px] = (uint8_t)(clamp01(v) * 255);
        }
}

static void sync_audio_rate(uint32_t fs)
{
    if (!fs) fs = 48000u;
    s_sample_rate = fs;
    eq_set_rate(fs);
    eq_configure(s_cfg.eq_preset != 0, settings_eq_gains());
}

static void load_track(uint32_t pos)
{
    if (s_count == 0) s_count = 1;
    if (pos >= s_count) pos %= s_count;
    s_track = pos;
    memset(&s_ptags, 0, sizeof s_ptags);
    if (s_custom_track && !s_pod) {
        snprintf(s_ptags.title, sizeof s_ptags.title, "%s", s_custom_title);
        snprintf(s_ptags.artist, sizeof s_ptags.artist, "%s", s_custom_artist);
        snprintf(s_ptags.album, sizeof s_ptags.album, "%s", s_custom_album);
        s_len = s_custom_len_ms ? s_custom_len_ms : 180000u;
        s_has_art = true;
        s_art_key = 99u;
        make_art(99u);
        uint32_t sr = s_custom_rate ? s_custom_rate : 48000u;
        uint32_t khz = sr / 1000u, frac = (sr % 1000u) / 100u;
        if (frac) snprintf(s_fmt_label, sizeof s_fmt_label, "%lu.%lu kHz", (unsigned long)khz, (unsigned long)frac);
        else      snprintf(s_fmt_label, sizeof s_fmt_label, "%lu kHz", (unsigned long)khz);
        sync_audio_rate(sr);
    } else if (s_pod) {
        char path[256];
        podcast_entry(pos, path, sizeof path);
        podcast_name(path, s_ptags.title, sizeof s_ptags.title);
        s_len = 2260000u;
        s_has_art = false;
        snprintf(s_fmt_label, sizeof s_fmt_label, "MP3 48k");
        sync_audio_rate(48000u);
    } else {
        const demo_track_t *t = &k_tracks[s_queue[pos]];
        snprintf(s_ptags.title, sizeof s_ptags.title, "%s", t->title);
        snprintf(s_ptags.artist, sizeof s_ptags.artist, "%s", k_artists[artist_of(t->album)].name);
        snprintf(s_ptags.album, sizeof s_ptags.album, "%s", k_albums[t->album].name);
        s_len = t->len_s * 1000u;
        s_has_art = true;
        s_art_key = t->album + 1u;
        make_art(t->album);
        static const char *const fmt[] = { "FLAC 48k", "FLAC 44.1k", "Opus 48k", "MP3 44.1k", "WAV 48k" };
        static const uint32_t rate[] = { 48000u, 44100u, 48000u, 44100u, 48000u };
        snprintf(s_fmt_label, sizeof s_fmt_label, "%s", fmt[t->album]);
        sync_audio_rate(rate[t->album]);
    }
    s_pos = 0;
    if (s_pod) {
        char path[256]; pod_progress_t pp;
        podcast_entry(pos, path, sizeof path); podcast_progress(path, &pp);
        if (pp.len_ms) s_len = pp.len_ms;
        if (pp.state == POD_STARTED) s_pos = pp.pos_ms;
    }
    s_pos_frac_ms = 0;
    s_tseq++;
    s_pseq++;
    s_pstate = (s_hp_in || !s_cfg.hp_detect) ? PLAYER_PLAYING : PLAYER_PAUSED;
    if (s_pstate == PLAYER_PAUSED) s_perr = PLAYER_ERR_NO_HEADPHONES;
}

bool player_play(const char *list, uint32_t pos, bool shuffle)
{
    unsigned first, n;
    snprintf(s_plist, sizeof s_plist, "%s", list ? list : "");
    s_pod = list && !strcmp(list, POD_LIST_SPEC);
    s_shuf = shuffle;
    s_file_list = false;
    s_custom_track = false;
    if (s_pod) {
        s_count = s_n_pods;
    } else {
        int l = list_index(list);
        s_count = N_TRACKS;
        for (unsigned i = 0; i < N_TRACKS; i++) s_queue[i] = k_song_az[i];
        if (list && sscanf(list, "@range:%u:%u", &first, &n) == 2 && first + n <= N_TRACKS) {
            s_count = n;
            for (unsigned i = 0; i < n; i++) s_queue[i] = (uint8_t)(first + i);
        } else if (l >= 0) {
            s_file_list = true;
            s_count = k_list_n[l];
            memcpy(s_queue, k_list_tracks[l], s_count);
        }
        if (shuffle)
            for (unsigned i = s_count - 1; i > 0; i--) {
                unsigned k = (unsigned)rand() % (i + 1); uint8_t t = s_queue[i];
                s_queue[i] = s_queue[k]; s_queue[k] = t;
            }
    }
    load_track(pos);
    return true;
}
bool player_resume_last(void) { return player_play("Focus.m3u", 0, false); }
void player_park(void)              {}
void player_unpark(void)            {}
void player_toggle_pause(void)
{
    if (s_pstate == PLAYER_PLAYING) s_pstate = PLAYER_PAUSED;
    else if (s_pstate == PLAYER_PAUSED) {
        if (!player_output_allowed()) { s_perr = PLAYER_ERR_NO_HEADPHONES; s_pseq++; return; }
        s_pstate = PLAYER_PLAYING;
    }
    s_pseq++;
}
void player_next(void)
{
    s_custom_track = false;
    if (s_track + 1 < s_count) load_track(s_track + 1);
    else load_track(0);
}
void player_prev(void)
{
    s_custom_track = false;
    if (s_pos > 3000u) { s_pos = 0; s_pseq++; return; }
    if (s_track > 0) load_track(s_track - 1);
    else load_track(s_count - 1);
}
bool player_seek_rel(int32_t d)
{
    int64_t np = (int64_t)s_pos + d;
    if (np < 0) np = 0;
    if (np > (int64_t)s_len) np = (int64_t)s_len;
    s_pos = (uint32_t)np;
    s_pseq++;
    return true;
}
uint32_t player_art_key(void)       { return s_has_art ? s_art_key : 0; }
void player_format_label(char *buf, unsigned len) { snprintf(buf, len, "%s", s_fmt_label); }
void player_stop(void)              { s_pstate = PLAYER_STOPPED; s_pseq++; }
uint8_t player_volume_step(void)    { return (uint8_t)((s_cfg.volume * 16u + 50u) / 100u); }
uint32_t player_skipped(void)       { return 2; }
void player_volume_delta(int8_t d)
{
    int s = (int)player_volume_step() + d;
    if (s < 0) s = 0;
    if (s > 16) s = 16;
    s_cfg.volume = (uint8_t)((s * 100 + 8) / 16);
}
player_state_t player_state(void)       { return s_pstate; }
const track_tags_t *player_tags(void)   { return &s_ptags; }
const uint8_t *player_art(void)         { return s_has_art ? s_part : NULL; }
const player_timing_t *player_timing(void)
{
    static player_timing_t t = { 1, 6, 9, 31 };
    return &t;
}
bool player_reload_art(void)            { return false; }
uint32_t player_pos_ms(void)            { return s_pos; }
uint32_t player_len_ms(void)            { return s_len; }
const char *player_playlist_file(void)  { return s_plist; }
bool player_shuffled(void)              { return s_shuf; }
uint32_t player_seq(void)               { return s_pseq; }
uint32_t player_track_seq(void)         { return s_tseq; }
player_err_t player_take_error(void)    { player_err_t e = s_perr; s_perr = PLAYER_ERR_NONE; return e; }
bool player_output_allowed(void)        { return !s_cfg.hp_detect || s_hp_in; }
uint32_t player_queue_count(void)       { return s_pstate == PLAYER_STOPPED || s_track + 1 >= s_count ? 0 : s_count - s_track - 1; }
bool player_queue_title(uint32_t n, char *b, uint32_t l)
{
    uint32_t pos = s_track + 1 + n;
    if (pos >= s_count) return false;
    if (s_pod) {
        char path[256];
        if (!podcast_entry(pos, path, sizeof path)) return false;
        podcast_name(path, b, l);
        return true;
    }
    snprintf(b, l, "%s", k_tracks[s_queue[pos]].title);
    return true;
}
bool player_jump(uint32_t n)            { load_track(s_track + 1 + n); return true; }
void player_set_loop(bool on)           { s_cfg.repeat = on ? 2 : 0; s_pseq++; }
bool player_loop(void)                  { return s_cfg.repeat == 2; }
bool player_can_remove(void)            { return s_pstate != PLAYER_STOPPED && s_file_list; }
bool player_remove_current(void)        
{
    if (s_count < 2) return false;
    memmove(&s_queue[s_track], &s_queue[s_track + 1], s_count - s_track - 1);
    s_count--;
    load_track(s_track % s_count);
    return true;
}
bool player_is_podcast(void)            { return s_pod && s_pstate != PLAYER_STOPPED; }
void player_speed_changed(void)         { s_pseq++; }
void player_timer_set(uint8_t m)
{
    s_timer = m;
    s_timer_rem_ms = (uint32_t)m * 60000u;
    if (m) s_cfg.timer_min = m;
    s_pseq++;
}
uint8_t player_timer_minutes(void)      { return s_timer; }

/* ---- remaining mocks ----------------------------------------------------- */

static usb_state_t s_usb = USB_OFF;
usb_state_t usb_app_state(void)         { return s_usb; }
bool usb_app_busy(void)                 { return s_usb == USB_MSC; }
bool usb_app_storage_owned(void)        { return s_usb == USB_MSC; }
const char *power_timeout_label(uint8_t i)
{
    static const char *const k[] = { "2 min", "5 min", "10 min", "30 min", "1 hour", "never" };
    return k[i < 6 ? i : 2];
}
void fuelgauge_enable(bool on, uint16_t mah) { (void)on; (void)mah; }
int fuelgauge_percent(void)             { return s_cfg.fuel_gauge ? 78 : -1; }
fwu_event_t fwu_poll(void)              { return FWU_EVT_NONE; }
const char *fwu_running_version(void)   { return FW_VERSION; }
bool fwu_previous(char *v, uint32_t l)  { snprintf(v, l, "3.0.0"); return true; }
uint32_t fwu_list(fwu_file_t *o, uint32_t max)
{
    if (max < 2) return 0;
    snprintf(o[0].name, sizeof o[0].name, "paper_mp3_v3.1.0_beta.bin");
    snprintf(o[0].version, sizeof o[0].version, "3.1.0");
    snprintf(o[1].name, sizeof o[1].name, "eink_mp3_v3.0.0_beta.bin");
    snprintf(o[1].version, sizeof o[1].version, "3.0.0");
    return 2;
}
bool fwu_install(const char *n, fwu_progress_cb cb, const char **e) { (void)n; (void)cb; *e = "Not in the demo"; return false; }
bool fwu_switch_previous(const char **e){ *e = "Not in the demo"; return false; }
void diag_note_reset(diag_reset_t k)    { (void)k; }
void diag_wd_hold(bool h)               { (void)h; }
uint32_t diag_stack_peak(void)          { return 14000; }
void diag_summary(char *b, int l)       { snprintf(b, l, "Last reset: page load"); }
bool npm1300_set_charge_current(uint16_t ma) { (void)ma; return true; }
bool npm1300_set_no_ntc(bool n)         { (void)n; return true; }
const char *npm1300_charger_state(void) { return s_usb != USB_OFF ? "charging" : "no USB"; }
bool npm1300_charging(void)             { return s_usb != USB_OFF; }
bool npm1300_battery_present(void)      { return true; }
uint8_t npm1300_battery_percent(void)   { return 78; }
bool npm1300_vbat_mv(uint16_t *mv)      { *mv = 3960; return true; }
bool npm1300_die_temp_c(int16_t *d)     { *d = 26; return true; }
bool cs43131_headphones_present(void)   { return s_hp_in; }
uint32_t pipe_out_rate(void)            { return s_sample_rate; }
bool pipe_bit_perfect(void)             { return !eq_active() && !(s_pod && settings_speed_x100(s_cfg.pod_speed) != 100); }

/* ---- audio synthesizer + real EQ / SOLA processing ----------------------- */

static uint32_t s_synth_step;                       /* frames since the start of the track */
static int32_t  s_audio_pcm[4096 * 2];
static uint32_t s_ts_rate;
static uint16_t s_ts_speed;
static int32_t  s_ts_tmp[2048 * 2];
static float    s_last_eq_rate;

/* Small generated pieces: a chord loop, bass, plucked notes and drums per album. Everything but the echo is a
 * function of time, so seeking just moves the clock.                                                       */
#define ECHO 16384
static float s_echo[ECHO][2], s_lp[4], s_form[2][2];
static uint32_t s_echo_i;
typedef struct { float bpm; int root; signed char chord[4][4]; float pad, bass, pluck, drum, bright; } song_t;
static const song_t k_music[] = {
    {  72, 45, {{0,7,12,16},{-4,8,12,15},{-7,5,12,17},{-2,10,14,17}}, .30f, .30f, .20f, .00f, .30f },
    {  84, 48, {{0,7,11,16},{-3,9,12,16},{-7,5,12,16},{-5,7,14,17}}, .20f, .34f, .20f, .55f, .45f },
    {  66, 50, {{0,7,14,16},{-5,7,11,16},{-3,9,12,16},{-7,9,12,17}}, .22f, .22f, .34f, .00f, .60f },
    { 118, 41, {{0,7,12,15},{-4,8,12,15},{3,10,15,19},{-2,10,14,17}}, .16f, .40f, .24f, 1.0f, .80f },
    { 100, 43, {{0,7,12,16},{5,9,12,17},{-3,9,12,16},{-5,7,11,14}}, .12f, .32f, .36f, .70f, .70f },
};
static float note(int m) { return 440.0f * powf(2.0f, (float)(m - 69) / 12.0f); }
static float osc(double t, float f, float b)          /* soft saw: six harmonics, brighter with b */
{
    double p = 2.0 * M_PI * (double)f * t; float v = 0, a = 1;
    for (int h = 1; h <= 6 && f * (float)h < 15000.0f; h++, a *= b) v += a * sinf((float)fmod(p * h, 2.0 * M_PI)) / (float)h;
    return v;
}
static uint32_t hash(uint32_t x) { x ^= x >> 15; x *= 0x2c1b3c6du; x ^= x >> 12; x *= 0x297a2d39u; return x ^ (x >> 15); }
static float noise(uint32_t i) { return (float)(int32_t)hash(i * 7919u + 13u) * (1.0f / 2147483648.0f); }

static void speech_block(float *o, int frames, int fs)       /* a voice-like murmur for the podcasts */
{
    for (int i = 0; i < frames; i++, s_synth_step++) {
        double t = (double)s_synth_step / fs; uint32_t syl = (uint32_t)(t * 4.6); float q = (float)(t * 4.6 - syl);
        uint32_t h = hash(syl + s_track * 977u); bool gap = (syl % 17u) > 14u || (h & 15u) == 0;
        float f0 = 108.0f + (float)((h >> 4) & 31u) - 14.0f * q, src = 2.0f * (float)fmod(t * f0, 1.0) - 1.0f;
        float env = gap ? 0 : sinf((float)M_PI * q); src = src * .7f + noise(s_synth_step) * (((h >> 9) & 3u) ? .05f : .5f);
        float out = 0; const float fr[2] = { 320.0f + (float)((h >> 11) & 7u) * 70.0f, 1100.0f + (float)((h >> 14) & 7u) * 210.0f };
        for (int k = 0; k < 2; k++) {
            float w = 2.0f * (float)M_PI * fr[k] / (float)fs, r = .965f, y = src * .05f + 2.0f * r * cosf(w) * s_form[k][0] - r * r * s_form[k][1];
            s_form[k][1] = s_form[k][0]; s_form[k][0] = y; out += y * (k ? .7f : 1.0f);
        }
        o[2 * i] = o[2 * i + 1] = out * env * .55f;
    }
}

static void synth_frame_block(float *o, int frames, int fs)
{
    if (s_pod) { speech_block(o, frames, fs); return; }
    unsigned id = s_queue[s_track % N_TRACKS], al = k_tracks[id].album; const song_t *m = &k_music[al];
    const int up = (int)(id - k_albums[al].track0), root = m->root + (int[]){ 0, 3, -2, 5 }[up & 3];
    const float bpm = m->bpm * (1.0f + .04f * (float)up); const double beat = 60.0 / bpm;
    const uint32_t delay = (uint32_t)(beat * .75 * fs) % ECHO;
    for (int i = 0; i < frames; i++, s_synth_step++) {
        const double t = (double)s_synth_step / fs, bt = t / beat; const uint32_t b = (uint32_t)bt, bar = b / 4u, e8 = (uint32_t)(bt * 2.0);
        const float fb = (float)(bt - b), f8 = (float)(bt * 2.0 - e8), fbar = (float)(bt / 4.0 - bar);
        const signed char *c = m->chord[(bar + (uint32_t)up) & 3u];
        const float in = bar < 2 ? (float)(bt / 8.0) : 1.0f, swell = sinf((float)M_PI * fbar), pe = .25f + .75f * powf(swell, .6f);
        float pl = 0, pr = 0;
        for (int k = 1; k < 4; k++) {
            float f = note(root + 12 + c[k]);
            pl += osc(t, f * 1.0025f, m->bright * .6f); pr += osc(t, f * .9975f, m->bright * .6f);
        }
        float g = m->pad * pe * in * .5f; pl *= g; pr *= g;
        float bs = osc(t, note(root - 12 + c[0]), .35f) * m->bass * (m->drum > 0 ? expf(-fb * 2.2f) : pe) * fminf(fb * 60.0f, 1.0f);
        uint32_t h = hash(e8 % 32u + id * 131u); float pk = 0;
        if (bar >= 2 && (h & 7u) < (m->pluck > .3f ? 6u : 4u))
            pk = osc(t, note(root + 24 + c[(h >> 3) & 3u] + ((h >> 6) & 1u ? 12 : 0)), m->bright) * m->pluck * expf(-f8 * (float)(beat * .5) * 9.0f) * fminf(f8 * 80.0f, 1.0f);
        float dr = 0, hat = 0;
        if (m->drum > 0 && bar >= 4) {
            bool four = m->bpm > 110; uint32_t q = b & 3u;
            if (four || q == 0 || q == 2) { float s_ = fb * (float)beat; dr += sinf(2.0f * (float)M_PI * (48.0f * s_ + 9.0f * (1.0f - expf(-s_ * 32.0f)))) * expf(-s_ * 9.0f) * .75f; }
            if (q == 1 || q == 3) { float s_ = fb * (float)beat; dr += noise(s_synth_step) * expf(-s_ * 20.0f) * .22f + sinf(2.0f * (float)M_PI * 185.0f * s_) * expf(-s_ * 24.0f) * .25f; }
            float n = noise(s_synth_step + 77u), hp = n - s_lp[2]; s_lp[2] = n;
            hat = hp * expf(-f8 * (float)(beat * .5) * ((e8 & 1u) ? 30.0f : 70.0f)) * .06f;
            dr *= m->drum; hat *= m->drum;
        }
        const uint32_t rd = (s_echo_i + ECHO - delay) % ECHO; float el = s_echo[rd][0], er = s_echo[rd][1];
        s_echo[s_echo_i][0] = pk * .8f + er * .42f; s_echo[s_echo_i][1] = pk * .45f + el * .42f; s_echo_i = (s_echo_i + 1u) % ECHO;
        float l = pl + bs + pk * .9f + el * .5f + dr + hat, r_ = pr + bs + pk * .7f + er * .5f + dr + hat * .7f;
        o[2 * i] = l * .62f / (1.0f + .35f * fabsf(l)); o[2 * i + 1] = r_ * .62f / (1.0f + .35f * fabsf(r_));
    }
}

/* ---- exported API -------------------------------------------------------- */

static uint8_t s_ev[32]; static unsigned s_ev_w, s_ev_r;
static void log_event(const btn_event_t *e) { s_ev[s_ev_w++ & 31u] = (uint8_t)(e->id << 4 | e->type); }
/* next button event as (button << 4 | type), or -1 */
EMU_EXPORT int emu_take_button_event(void)
{
    if (s_ev_w - s_ev_r > 32u) s_ev_r = s_ev_w - 32u;
    return s_ev_r == s_ev_w ? -1 : s_ev[s_ev_r++ & 31u];
}

EMU_EXPORT void emu_init(void)
{
    sort_songs();
    s_tick = 1000u;
    s_reboot_pending = false;
    s_booted = false;
    s_splash_until = s_tick + 700u;
    s_n_full = s_n_partial = 0;
    s_refresh_flags = 0;
    s_usb = USB_OFF;
    s_hp_in = true;
    s_nofs = false;
    s_lib_wants = s_lib_busy = s_lib_excl = false;
    s_rep_pending = s_rep_acked = false;
    s_pstate = PLAYER_STOPPED;
    s_pos = 0;
    s_pos_frac_ms = 0;
    s_timer = 0;
    s_timer_rem_ms = 0;
    s_custom_track = false;
    s_g_pk = NULL;
    s_g_on = true;
    if (ts_active()) { ts_end(); s_ts_rate = 0; s_ts_speed = 0; }
    memset(s_btn_down, 0, sizeof s_btn_down);

    reset_cfg();
    cs43131_set_hv(s_cfg.hp_highz);
    gfx_set_invert(s_cfg.dark_mode);
    settings_apply_input();
    settings_apply_display();
    sync_audio_rate(48000u);

    buttons_init();
    for (int i = 0; i < 100; i++) {
        s_tick++;
        buttons_tick_1ms();
    }
    s_splash_until = s_tick + 700u;
    ui_splash();
}

EMU_EXPORT void emu_set_button(int btn_id, int pressed)
{
    if (btn_id < 0 || btn_id >= BTN_COUNT) return;
    s_btn_down[btn_id] = (pressed != 0);
}

EMU_EXPORT void emu_send_event(int btn_id, int ev_type)
{
    if (!s_booted) {
        ui_init(true, !s_nofs);
        s_booted = true;
    }
    if (btn_id < 0 || btn_id >= BTN_COUNT) return;
    if (ev_type < BTN_EV_SHORT || ev_type > BTN_EV_CHORD) return;
    btn_event_t ev = { (btn_id_t)btn_id, (btn_event_type_t)ev_type, s_tick };
    ui_handle_button(&ev);
    ui_poll();
}

EMU_EXPORT void emu_set_dev_chord_hold(int on)
{
    s_btn_down[BTN_SW2] = (on != 0);
    s_btn_down[BTN_SW3] = (on != 0);
}

EMU_EXPORT void emu_tick(uint32_t dt_ms)
{
    if (dt_ms > 5000u) dt_ms = 5000u;

    for (uint32_t i = 0; i < dt_ms; i++) {
        s_tick++;
        buttons_tick_1ms();
        btn_event_t ev;
        while (buttons_get_event(&ev)) {
            if (!s_booted) {
                ui_init(true, !s_nofs);
                s_booted = true;
            }
            log_event(&ev);
            ui_handle_button(&ev);
        }
        if (buttons_reboot_request() != BTN_REBOOT_NONE || s_reboot_pending) {
            emu_init();
            return;
        }
    }

    if (!s_booted && (int32_t)(s_tick - s_splash_until) >= 0) {
        ui_init(true, !s_nofs);
        s_booted = true;
    }

    /* Animated library build scenario */
    if (s_lib_busy) {
        s_lib_sim_accum += dt_ms;
        if (s_lib_sim_accum >= 120u) {
            s_lib_sim_done += s_lib_sim_accum / 40u;
            s_lib_sim_accum %= 40u;
            if (s_lib_sim_done >= 120u) {
                s_lib_sim_done = 120u;
                s_lib_busy = false;
                s_lib_wants = false;
            }
        }
    }

    /* USB prompt resolution */
    if (s_usb == USB_PROMPT) {
        ui_usb_choice_t ch = ui_usb_choice();
        if (ch == UI_USB_MSC) {
            s_usb = USB_MSC;
            ui_usb_mode_changed();
        } else if (ch == UI_USB_CHARGE) {
            s_usb = USB_OFF;
            ui_close_usb_prompt();
            ui_toast("Charging only");
        }
    }

    /* Playback timer & position advance */
    if (s_pstate == PLAYER_PLAYING) {
        uint32_t speed = s_pod ? settings_speed_x100(s_cfg.pod_speed) : 100u;
        uint32_t adv100 = dt_ms * speed + s_pos_frac_ms;
        s_pos += adv100 / 100u;
        s_pos_frac_ms = adv100 % 100u;
        if (s_len && s_pos >= s_len) {
            if (s_cfg.repeat == 2) { s_pos = 0; s_pseq++; }
            else player_next();
        }
        if (s_timer && s_timer_rem_ms) {
            if (dt_ms >= s_timer_rem_ms) {
                s_timer_rem_ms = 0;
                s_timer = 0;
                s_pstate = PLAYER_PAUSED;
                s_pseq++;
                ui_toast("Sleep timer ended");
            } else {
                s_timer_rem_ms -= dt_ms;
            }
        }
    }

    if (s_booted) ui_poll();
}

EMU_EXPORT uint8_t *emu_render_rgba(int paper_tint)
{
    static const uint8_t k_paper[4][3] = {
        { 234, 230, 218 },  /* 0 white  #EAE6DA */
        { 183, 179, 168 },  /* 1 light  #B7B3A8 */
        { 110, 107,  98 },  /* 2 dark   #6E6B62 */
        {  26,  26,  24 },  /* 3 black  #1A1A18 */
    };
    static const uint8_t k_raw[4][3] = {
        { 255, 255, 255 },
        { 170, 170, 170 },
        {  85,  85,  85 },
        {   0,   0,   0 },
    };
    const uint8_t (*pal)[3] = paper_tint ? k_paper : k_raw;

    for (int i = 0; i < 40000; i++) {
        int x = i % 200, y = i / 200;
        unsigned code = (s_fb[i >> 3] & (0x80u >> (i & 7))) ? 0u : 3u;
        if (s_g_on && s_g_pk && x >= s_g_x && x < s_g_x + s_g_w && y >= s_g_y && y < s_g_y + s_g_h) {
            int k = (y - s_g_y) * (s_g_w / 4) + (x - s_g_x) / 4;
            code = (unsigned)((s_g_pk[k] >> (2 * ((x - s_g_x) & 3))) & 3u);
        }
        int o = i * 4;
        s_rgba[o]     = pal[code][0];
        s_rgba[o + 1] = pal[code][1];
        s_rgba[o + 2] = pal[code][2];
        s_rgba[o + 3] = 255;
    }
    return s_rgba;
}

EMU_EXPORT int emu_take_refresh_event(void)
{
    int f = s_refresh_flags;
    s_refresh_flags = 0;
    return f;
}

EMU_EXPORT void emu_set_headphones(int plugged)
{
    bool p = (plugged != 0);
    if (p == s_hp_in) return;
    s_hp_in = p;
    if (!s_hp_in && s_cfg.hp_detect && s_pstate == PLAYER_PLAYING) {
        s_pstate = PLAYER_PAUSED;
        s_pseq++;
        ui_toast("Headphones unplugged");
    } else if (s_hp_in) {
        ui_toast("Headphones connected");
    }
    if (s_booted) ui_poll();
}

EMU_EXPORT void emu_set_usb(int connected)
{
    if (!s_booted) {
        ui_init(true, !s_nofs);
        s_booted = true;
    }
    if (connected) {
        s_usb = USB_PROMPT;
        ui_show_usb_prompt();
        if (s_cfg.usb_default == 1) {
            s_usb = USB_MSC;
            ui_usb_mode_changed();
        } else if (s_cfg.usb_default == 3) {
            s_usb = USB_OFF;
            ui_toast("Charging only");
        }
    } else {
        s_usb = USB_OFF;
        ui_close_usb_prompt();
        ui_usb_mode_changed();
    }
    ui_poll();
}

EMU_EXPORT void emu_trigger_scenario(int id)
{
    if (!s_booted && id != 3) {
        ui_init(true, !s_nofs);
        s_booted = true;
    }
    switch (id) {
    case 0:
        library_rebuild();
        break;
    case 1:
        memset(&s_rep, 0, sizeof s_rep);
        s_rep.songs = 1243;
        s_rep.fail[LIB_R_ALAC] = 8;
        s_rep.fail[LIB_R_FRAG] = 4;
        s_rep.fail[LIB_R_MEMORY] = 1;
        s_rep.over_songs = 84;
        s_rep.path_long = 2;
        s_rep.he_aac = 3;
        s_rep.organised = 310;
        s_rep_pending = true;
        s_lib_wants = true;
        s_lib_busy = true;
        s_lib_sim_done = 116;
        s_lib_sim_accum = 0;
        break;
    case 2:
        s_nofs = true;
        s_nofs_seq++;
        break;
    case 3:
        emu_init();
        return;
    default:
        break;
    }
    ui_poll();
}

EMU_EXPORT void emu_set_custom_track(const char *title, const char *artist, const char *album,
                                     uint32_t len_ms, uint32_t sample_rate)
{
    if (!s_booted) {
        ui_init(true, !s_nofs);
        s_booted = true;
    }
    snprintf(s_custom_title, sizeof s_custom_title, "%s", title && title[0] ? title : "Local track");
    snprintf(s_custom_artist, sizeof s_custom_artist, "%s", artist && artist[0] ? artist : "Local file");
    snprintf(s_custom_album, sizeof s_custom_album, "%s", album && album[0] ? album : "Browser upload");
    s_custom_len_ms = len_ms;
    s_custom_rate   = sample_rate ? sample_rate : 48000u;
    s_custom_track = true;
    s_pod = s_file_list = false;
    s_count = 1u;
    snprintf(s_plist, sizeof s_plist, "@file");
    load_track(0);
    /* open Now Playing as a long press of play does */
    uint8_t quick = s_cfg.quick_key;
    s_cfg.quick_key = QK_SKIPS;
    emu_send_event(BTN_SW1, BTN_EV_LONG);
    s_cfg.quick_key = quick;
    ui_toast("Local file loaded");
    ui_poll();
}

/* EQ from the page: a preset, or one band of the custom curve */
EMU_EXPORT const char *emu_eq_preset_name(int p) { return p >= 0 && p < EQ_PRESET_COUNT ? eq_preset_name((uint8_t)p) : ""; }
EMU_EXPORT void emu_set_eq_preset(int p)
{
    if (p < 0 || p >= EQ_PRESET_COUNT) return;
    s_cfg.eq_preset = (uint8_t)p;
    settings_apply_eq();
}
EMU_EXPORT void emu_set_eq_band(int band, int gain)
{
    if (band < 0 || band >= EQ_BANDS) return;
    if (s_cfg.eq_preset != EQ_PRESET_CUSTOM) memcpy(s_cfg.eq_custom, settings_eq_gains(), sizeof s_cfg.eq_custom);
    s_cfg.eq_custom[band] = (int8_t)(gain < -EQ_GAIN_MAX ? -EQ_GAIN_MAX : gain > EQ_GAIN_MAX ? EQ_GAIN_MAX : gain);
    s_cfg.eq_preset = EQ_PRESET_CUSTOM;
    settings_apply_eq();
}

EMU_EXPORT void emu_clear_custom_track(void)
{
    s_custom_track = false;
}

EMU_EXPORT int emu_audio_fill(float *buf_lr, int frames, int sample_rate, int has_external_pcm)
{
    if (!buf_lr || frames <= 0) return 0;
    if (s_pstate != PLAYER_PLAYING || s_cfg.volume == 0 || !player_output_allowed()) {
        memset(buf_lr, 0, (size_t)frames * 2u * sizeof(float));
        return 0;
    }
    if (sample_rate < 8000) sample_rate = 48000;
    {
        static uint32_t seq = ~0u, speed_ = 100;
        uint32_t want = (uint32_t)((uint64_t)s_pos * (uint32_t)sample_rate / 1000u), sp = s_pod ? settings_speed_x100(s_cfg.pod_speed) : 100u;
        int64_t d = (int64_t)want - (int64_t)s_synth_step;
        if (seq != s_tseq || speed_ != sp || d > sample_rate || -d > (int64_t)sample_rate * 2) s_synth_step = want;
        seq = s_tseq; speed_ = sp;
    }
    if (s_last_eq_rate != (float)sample_rate) {
        s_last_eq_rate = (float)sample_rate;
        eq_set_rate((uint32_t)sample_rate);
        eq_configure(s_cfg.eq_preset != 0, settings_eq_gains());
    }

    int vol_code = (100 - (int)s_cfg.volume) * 127 / 100;
    float gain = powf(10.0f, -0.5f * (float)vol_code / 20.0f);
    bool use_ts = s_pod && settings_speed_x100(s_cfg.pod_speed) != 100u &&
                  !has_external_pcm && (uint32_t)sample_rate <= TS_MAX_RATE;
    if (use_ts) {
        uint16_t sp = settings_speed_x100(s_cfg.pod_speed);
        if (!ts_active() || s_ts_rate != (uint32_t)sample_rate) {
            (void)ts_begin((uint32_t)sample_rate, sp);
            s_ts_rate = (uint32_t)sample_rate;
            s_ts_speed = sp;
        } else if (s_ts_speed != sp) {
            ts_set_speed(sp);
            s_ts_speed = sp;
        }
    } else if (ts_active()) {
        ts_end();
        s_ts_rate = 0;
    }

    int pos = 0;
    while (pos < frames) {
        int k = frames - pos;
        if (k > 2048) k = 2048;
        float *dst = buf_lr + pos * 2;
        if (use_ts && ts_active()) {
            int got = 0;
            while (got < k) {
                uint32_t pulled = ts_pull(s_audio_pcm + got * 2, (uint32_t)(k - got));
                if (pulled > 0) { got += (int)pulled; continue; }
                uint32_t room = ts_room();
                if (!room) break;
                if (room > 1024u) room = 1024u;
                synth_frame_block(dst, (int)room, sample_rate);
                for (uint32_t i = 0; i < room * 2u; i++) {
                    float v = dst[i];
                    if (v > 0.9999f) v = 0.9999f;
                    if (v < -1.0f) v = -1.0f;
                    s_ts_tmp[i] = (int32_t)lrintf(v * 2147483520.0f);
                }
                ts_push(s_ts_tmp, room);
            }
        } else {
            if (!has_external_pcm) synth_frame_block(dst, k, sample_rate);
            for (int i = 0; i < k * 2; i++) {
                float v = dst[i];
                if (v > 0.9999f) v = 0.9999f;
                if (v < -1.0f) v = -1.0f;
                s_audio_pcm[i] = (int32_t)lrintf(v * 2147483520.0f);
            }
        }
        if (eq_active()) eq_process(s_audio_pcm, (uint32_t)k);
        for (int i = 0; i < k * 2; i++) {
            float v = ((float)s_audio_pcm[i] * (1.0f / 2147483648.0f)) * gain;
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            dst[i] = v;
        }
        pos += k;
    }
    return 1;
}

static void json_esc(char *dst, size_t cap, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 2 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 3 >= cap) break;
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c < 0x20u) {
            dst[j++] = ' ';
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static char s_json[1024];

EMU_EXPORT const char *emu_status_json(void)
{
    char jt[192], ja[128], jal[128], jf[48];
    json_esc(jt, sizeof jt, s_ptags.title);
    json_esc(ja, sizeof ja, s_ptags.artist);
    json_esc(jal, sizeof jal, s_ptags.album);
    json_esc(jf, sizeof jf, s_fmt_label);
    const int8_t *g = settings_eq_gains();
    int vol_code = (100 - (int)s_cfg.volume) * 127 / 100;
    snprintf(s_json, sizeof s_json,
        "{\"playing\":%s,\"paused\":%s,\"podcast\":%s,\"volume\":%u,\"volStep\":%u,\"volDb\":%.1f,"
        "\"darkMode\":%s,\"artGray\":%s,\"grayActive\":%s,\"eqPreset\":%u,\"eqPresetName\":\"%s\","
        "\"eqActive\":%s,\"eqPreampTenths\":%d,\"eqGains\":[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d],"
                "\"hpIn\":%s,\"hpHighZ\":%s,\"usbState\":%d,\"fullRefreshes\":%u,\"partialRefreshes\":%u,"
        "\"title\":\"%s\",\"artist\":\"%s\",\"album\":\"%s\",\"format\":\"%s\","
        "\"posMs\":%lu,\"lenMs\":%lu,\"speedX100\":%u,\"bitPerfect\":%s,\"devMode\":%s,"
        "\"customTrack\":%s,\"sampleRate\":%lu}",
        s_pstate == PLAYER_PLAYING ? "true" : "false",
        s_pstate == PLAYER_PAUSED ? "true" : "false",
        s_pod ? "true" : "false",
        (unsigned)s_cfg.volume, (unsigned)player_volume_step(),
        s_cfg.volume == 0 ? -99.9 : -0.5 * (double)vol_code,
        s_cfg.dark_mode ? "true" : "false",
        s_cfg.art_gray ? "true" : "false",
        eink_gray_active() ? "true" : "false",
        (unsigned)s_cfg.eq_preset, eq_preset_name(s_cfg.eq_preset),
        eq_active() ? "true" : "false",
        eq_preamp_tenths(),
        g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9],
        s_hp_in ? "true" : "false",
        s_cs_hv ? "true" : "false",
        (int)s_usb,
        s_n_full, s_n_partial,
        jt, ja, jal, jf,
        (unsigned long)s_pos, (unsigned long)s_len,
        (unsigned)(s_pod ? settings_speed_x100(s_cfg.pod_speed) : 100u),
        pipe_bit_perfect() ? "true" : "false",
        s_cfg.dev_mode ? "true" : "false",
        s_custom_track ? "true" : "false",
        (unsigned long)s_sample_rate);
    return s_json;
}
