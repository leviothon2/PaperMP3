/* UI simulator: the firmware's real app/ui.c, drivers/gfx.c, fonts and audio/eq.c on the PC, with
 * the player, library, storage, USB and panel replaced by small mocks. A script of key presses
 * walks the screens and each one is written as a 200x200 8-bit raw image (run.sh turns them into
 * PNGs and a contact sheet). It also checks behaviour: wrap-around, section rows are skipped, the
 * quick menu's triggers, the sleep-timer indicator, the remove confirmation and the queue jump. */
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
#include "Core/Inc/clock.h"
#include "Core/Inc/diag.h"
#include "drivers/eink.h"
#include "drivers/gfx.h"
#include "drivers/npm1300.h"
#include "drivers/cs43131.h"
#include "audio/audio_pipeline.h"
#include "audio/eq.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- time ---- */
static uint32_t now_ms = 100000;
uint32_t HAL_GetTick(void) { return now_ms; }
volatile uint32_t g_diag_step;

/* ---- panel mock ---- */
static uint8_t fb[5000];
static unsigned n_full, n_partial;
uint8_t *eink_framebuffer(void) { return fb; }
void eink_refresh_full(void) { n_full++; }
void eink_refresh_full_fast(void) { n_full++; }
void eink_boot_screen(void) { n_full++; }
void eink_refresh_partial(void) { n_partial++; }
void eink_refresh_partial_clean(void) { n_partial++; }
void eink_refresh_partial_area(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; n_partial++; }
bool eink_service(void) { return false; }
bool eink_settling(void) { return false; }
void eink_settle(void) {}
void eink_sleep(void) {}
bool eink_is_asleep(void) { return false; }
void eink_power_off(void) {}
void eink_power_on(void) {}
static unsigned n_short;
void eink_next_update_short(void) { n_short++; }
void eink_set_ink(uint8_t p) { (void)p; }
void eink_set_halo(uint8_t r) { (void)r; }
void eink_set_spi_fast(bool on) { (void)on; }
bool eink_clean_due(void) { return false; }
bool eink_failed(void) { return false; }
const eink_stats_t *eink_stats(void) { static eink_stats_t s = { 412, 388, 21, 1840, 0, 3 }; return &s; }
/* 2.9.0 grayscale: the screenshots show the gray view as the panel's four true shades */
static const uint8_t *g_pk; static int g_x, g_y, g_w, g_h; static bool g_on = true;
void eink_gray_view(const uint8_t *p, uint8_t x, uint8_t y, uint8_t w, uint8_t h) { g_pk = p; g_x = x; g_y = y; g_w = w; g_h = h; }
void eink_gray_enable(bool on) { g_on = on; }
bool eink_gray_active(void) { return g_on; }   /* the session stays gray once art was shown */

/* ---- settings mock ---- */
static settings_t cfg = { .volume = 40, .anim_speed = 1, .album_art = true, .art_gray = true, .sleep_timeout = 2,
    .charge_ma = 350, .gapless = true, .batt_mah = 700, .ink = 8, .spi_fast = true, .hp_detect = true,
    .pod_speed = 1, .timer_min = 20, .timer_fade_s = 30, .sw1_double = true, .long_ms = 700,
    .sd_clock_div = 2, .sd_4bit = true, .lab_mask = PL_MASK_DEFAULT, .pl_pause = 1, .pl_progress = 2,
    .pl_batt = 3, .pl_tick = 1 };
settings_t *settings_get(void) { return &cfg; }
void settings_save(void) {}
void settings_flush(void) {}
bool settings_mounted(void) { return true; }
uint32_t settings_mount_seq(void) { return 1; }
/* 3.0.0 mocks: format offer, library check, volume steps                */
static bool m_nofs; static uint32_t m_nofs_seq; static int m_formatted;
bool settings_card_unformatted(void) { return m_nofs; }
uint32_t settings_nofs_seq(void) { return m_nofs_seq; }
bool settings_format_card(void) { m_formatted++; m_nofs = false; return true; }
void settings_apply_eq(void) { eq_configure(cfg.eq_preset != 0, settings_eq_gains()); }
const int8_t *settings_eq_gains(void) { const int8_t *g = eq_preset_gains(cfg.eq_preset); return g ? g : cfg.eq_custom; }
void settings_apply_input(void) {}
void settings_apply_display(void) { }

/* ---- power lab mock (2.8.0) ---- */
static uint16_t quar;
static unsigned n_lab_changes;
static pl_stats_t lab_st = { .window_t0 = 0, .ls_n = 412, .ls_ms = 81000, .ls_max_ms = 1000, .wake_btn = 37,
    .wake_rtc = 360, .wake_codec = 1, .clk_switches = 14, .boost_ms = 9000, .pwm_ms = 4200,
    .pwm_switches = 80, .hsi48_ms = 900, .hsi48_starts = 22, .panel_analog_ms = 3100, .codec_stby_n = 3,
    .dma_xfers = 640 };
static const char *const k_pl_names[PL_COUNT] = { "Sleep between keys", "Codec standby",
    "BUCK1 PWM on demand", "PWM off in playback", "Cruise clock", "Sleep in waits", "Panel DMA",
    "HSI48 on demand", "Short booster tail" };
bool pl_on(pl_feature_t f) { return (cfg.lab_mask & (1u << f)) && !(quar & (1u << f)); }
const char *pl_name(pl_feature_t f) { return k_pl_names[f]; }
uint16_t pl_quarantined(void) { return quar; }
void pl_clear_quarantine(void) { quar = 0; }
void pl_quarantine(pl_feature_t f) { quar |= (uint16_t)(1u << f); }
uint32_t pl_pause_off_ms(void) { static const uint16_t k[] = { 3, 5, 10, 30 }; return k[cfg.pl_pause] * 1000u; }
uint32_t pl_progress_ms(void) { static const uint8_t k[] = { 5, 8, 10 }; return k[cfg.pl_progress] * 1000u; }
uint32_t pl_batt_poll_ms(void) { static const uint8_t k[] = { 1, 5, 10, 30 }; return k[cfg.pl_batt] * 1000u; }
uint32_t pl_lsleep_tick_ms(void) { static const uint16_t k[] = { 250, 1000, 5000 }; return k[cfg.pl_tick]; }
const char *pl_param_text(int w, char *b, int n)
{
    switch (w) {
    case PLP_PAUSE:    snprintf(b, n, "%u s", (unsigned)(pl_pause_off_ms() / 1000)); break;
    case PLP_PROGRESS: snprintf(b, n, "%u s", (unsigned)(pl_progress_ms() / 1000)); break;
    case PLP_BATT:     snprintf(b, n, "%u s", (unsigned)(pl_batt_poll_ms() / 1000)); break;
    case PLP_TICK:     snprintf(b, n, "%u ms", (unsigned)pl_lsleep_tick_ms()); break;
    default:           snprintf(b, n, "%s", cfg.pl_cruise ? "AHB /4" : "48 MHz"); break;
    }
    return b;
}
void pl_param_next(int w)
{
    if (w == PLP_PAUSE) cfg.pl_pause = (uint8_t)((cfg.pl_pause + 1) % 4);
    if (w == PLP_PROGRESS) cfg.pl_progress = (uint8_t)((cfg.pl_progress + 1) % 3);
    if (w == PLP_BATT) cfg.pl_batt = (uint8_t)((cfg.pl_batt + 1) % 4);
    if (w == PLP_TICK) cfg.pl_tick = (uint8_t)((cfg.pl_tick + 1) % 3);
    if (w == PLP_CRUISE) cfg.pl_cruise = (uint8_t)((cfg.pl_cruise + 1) % 2);
}
void pl_event(pl_event_t e, uint16_t a) { (void)e; (void)a; }
pl_stats_t *pl_stats(void) { lab_st.window_t0 = now_ms - 100000u; return &lab_st; }
void pl_stats_reset(void) { }
void pl_stats_flush(void) { }
void pl_write_row_now(void) { }
void pl_features_changed(void) { n_lab_changes++; }
clk_mode_t clk_mode(void) { return CLK_CRUISE; }
void cs43131_set_hv(bool on) { (void)on; }
bool cs43131_clocks_on(void) { return false; }
void settings_sd_status(char *b, unsigned n) { snprintf(b, n, "SD ok, 12 MHz 4-bit"); }
uint16_t settings_speed_x100(uint8_t i) { static const uint16_t k[] = { 80, 100, 120, 150, 175, 200 }; return k[i < 6 ? i : 1]; }

/* ---- library / playlists / podcasts mock ---- */
static const char *k_artists[] = { "Bonobo", "Caribou", "Four Tet", "Khruangbin", "Nils Frahm", "Tycho", "Yussef Dayes" };
static const char *k_albums[] = { "Awake", "Black Sands", "Dive", "Migration", "Mordechai", "New Energy", "Our Love", "Spaces" };
static const char *k_songs[] = { "A Walk", "Adrift", "Awake", "Break Apart", "Cirrus", "Daydream", "Dive", "Kerala",
    "Kong", "L", "Montana", "Outlier", "Says", "See", "Spectre", "Time Moves Slow (feat. Sam Herring)", "Two Thousand and Seventeen" };
#define N(a) (sizeof(a) / sizeof(a[0]))
void library_request(void) {}
void library_rebuild(void) {}
lib_state_t library_state(void) { return LIB_READY; }
bool library_ready(void) { return true; }
uint8_t library_progress(void) { return 42; }
uint32_t library_sig(void) { return 0x1234; }
uint32_t library_track_count(void) { return N(k_songs); }
uint32_t library_artist_count(void) { return N(k_artists); }
uint32_t library_album_count(void) { return N(k_albums); }
bool library_artist(uint32_t i, lib_artist_t *o) { if (i >= N(k_artists)) return false; memset(o, 0, sizeof *o); snprintf(o->name, sizeof o->name, "%s", k_artists[i]); o->n_albums = 2; o->first_album = i % 6; o->n_tracks = 9; return true; }
bool library_album(uint32_t i, lib_album_t *o) { if (i >= N(k_albums)) return false; memset(o, 0, sizeof *o); snprintf(o->name, sizeof o->name, "%s", k_albums[i]); o->n_tracks = 8; o->first_track = i; return true; }
bool library_album_az(uint32_t p, uint32_t *a) { *a = p; return p < N(k_albums); }
bool library_song_az(uint32_t p, uint32_t *t) { *t = p; return p < N(k_songs); }
bool library_track(uint32_t i, lib_track_t *o) { memset(o, 0, sizeof *o); snprintf(o->title, sizeof o->title, "%s", k_songs[i % N(k_songs)]); o->trackno = (uint16_t)(i % 8 + 1); return true; }
bool library_title_for_path(const char *p, char *t, uint32_t l) { (void)p; (void)t; (void)l; return false; }
static bool m_lib_wants, m_lib_busy, m_lib_excl; static int m_park, m_unpark; static uint32_t m_chord;
bool library_busy(void) { return m_lib_busy; }
bool library_wants_exclusive(void) { return m_lib_wants && !m_lib_excl; }
void library_exclusive(bool on) { m_lib_excl = on; }
void library_build_info(lib_build_info_t *b) { b->phase = LIB_PHASE_ART; b->done = 34; b->total = 120; b->skipped = 1; }
void player_park(void) { m_park++; }
void player_unpark(void) { m_unpark++; }
uint32_t buttons_nav_chord_ms(void) { return m_chord; }

void library_art_recheck(void) {}
static bool m_rep_pending, m_rep_acked; static lib_report_t m_rep;
bool library_report(lib_report_t *o) { *o = m_rep; return m_rep_pending || m_rep_acked; }
bool library_report_pending(void) { return m_rep_pending; }
void library_report_ack(void) { m_rep_pending = false; m_rep_acked = true; }
uint32_t library_problem_count(void) { return 6; }
bool library_problem(uint32_t n, char *w, uint32_t wl, char *p, uint32_t pl)
{
    static const char *const r[] = { "Apple Lossless", "Fragmented M4A", "Too big for memory",
        "Path too long", "Apple Lossless", "HE-AAC (untested, plays)" };
    static const char *const f[] = { "01 Hikari.m4a", "Track 07 (YouTube).m4a", "Live 2003 (192k).flac",
        "A very long file name that the scan could not fit.m4a", "02 Automatic.m4a", "Radio edit.m4a" };
    if (n >= 6) return false;
    snprintf(w, wl, "%s", r[n]);
    snprintf(p, pl, "/Music/%s", f[n]);
    return true;
}
const char *library_reason_text(unsigned r)
{
    static const char *const t[] = { "Apple Lossless", "Copy-protected", "Fragmented M4A", "Over 2 channels",
        "Unsupported codec", "DSD256", "Too big for memory", "Damaged file" };
    return r < 8 ? t[r] : "?";
}
#include "artcache.h"
const artcache_stats_t *artcache_stats(void) { static artcache_stats_t s = { 212, 3, 0, 840, 9 }; return &s; }

static const char *k_lists[] = { "Evening", "Focus", "Gym", "Road trip" };
uint32_t playlist_enumerate(playlist_desc_t *o, uint32_t max) { uint32_t n = 0; for (; n < N(k_lists) && n < max; n++) { snprintf(o[n].name, PL_NAME_MAX, "%s", k_lists[n]); snprintf(o[n].file, PL_NAME_MAX, "%s.m3u", k_lists[n]); } return n; }
bool playlist_scan_needed(void) { return false; }
uint32_t playlist_browse_open(const char *f) { (void)f; return 9; }
void playlist_browse_close(void) {}
uint32_t playlist_browse_count(void) { return 9; }
bool playlist_browse_entry(uint32_t n, char *p, uint32_t l) { snprintf(p, l, "0:/Music/%s.flac", k_songs[(n * 3) % N(k_songs)]); return true; }

static const char *k_pods[] = { "99pi 512 - The Lost Subways", "Cautionary Tales - The Dunning-Kruger Hijack",
    "Darknet Diaries 141", "Hardcore History 70", "In Our Time - The Kalevala", "Radiolab - Colors", "Reply All 158" };
static uint32_t n_pods = N(k_pods);
uint32_t podcast_refresh(void) { return n_pods; }
bool podcast_entry(uint32_t n, char *p, uint32_t l) { if (n >= n_pods) return false; snprintf(p, l, "0:/Podcasts/%s.mp3", k_pods[n]); return true; }
void podcast_name(const char *path, char *buf, uint32_t len) { const char *b = strrchr(path, '/'); snprintf(buf, len, "%s", b ? b + 1 : path); char *d = strrchr(buf, '.'); if (d) *d = 0; }
void podcast_progress(const char *path, pod_progress_t *o)
{
    *o = (pod_progress_t){ POD_NEW, 0, 0 };
    if (strstr(path, "99pi"))       *o = (pod_progress_t){ POD_DONE, 0, 2400000 };
    if (strstr(path, "Cautionary")) *o = (pod_progress_t){ POD_STARTED, 700000, 2260000 };
    if (strstr(path, "Hardcore"))   *o = (pod_progress_t){ POD_STARTED, 3600000, 14500000 };
    if (strstr(path, "Radiolab"))   *o = (pod_progress_t){ POD_DONE, 0, 1800000 };
}

/* ---- player mock ---- */
static player_state_t p_state = PLAYER_STOPPED;
static track_tags_t p_tags;
static uint8_t p_art[ART_SIZE * ART_SIZE];
static bool p_has_art = true, p_shuf, p_pod, p_file_list;
static uint32_t p_art_key;                 /* 3.1.0: 3 songs per album/cover */
static unsigned n_seek_rel, n_skip;
static int32_t  seek_rel_sum;
static uint32_t p_seq, p_tseq, p_pos, p_len = 247000, p_track, p_count = 12;
static player_err_t p_err;
static uint8_t p_timer;
static char p_list[64];
static bool hp_in = true;
static unsigned n_removed, n_jump;

static void make_art(uint32_t seed)
{
    for (int y = 0; y < ART_SIZE; y++) for (int x = 0; x < ART_SIZE; x++) {
        double dx = x - 60 - 20 * sin(seed), dy = y - 60, r = sqrt(dx * dx + dy * dy);
        double v = 128 + 100 * sin(r / (5.0 + seed % 4)) * cos((x + y * (1 + seed % 3)) / 23.0);
        if (r < 22) v = 235; if (y > 96) v = 40 + (x * 150) / 120;
        p_art[y * ART_SIZE + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}
static void load(uint32_t pos)
{
    p_track = pos;
    memset(&p_tags, 0, sizeof p_tags);
    if (p_pod) { char path[256]; podcast_entry(pos, path, sizeof path); podcast_name(path, p_tags.title, sizeof p_tags.title); p_len = 2260000; p_has_art = false; }
    else { snprintf(p_tags.title, sizeof p_tags.title, "%s", k_songs[(pos * 5 + 4) % N(k_songs)]); snprintf(p_tags.artist, sizeof p_tags.artist, "%s", k_artists[pos % N(k_artists)]);
           snprintf(p_tags.album, sizeof p_tags.album, "%s", k_albums[pos % N(k_albums)]); p_len = 200000 + pos * 17000; p_has_art = true;
           p_art_key = pos / 3u + 1u; make_art(p_art_key); }
    p_pos = 0; p_tseq++; p_seq++;
    p_state = hp_in || !cfg.hp_detect ? PLAYER_PLAYING : PLAYER_PAUSED;
    if (p_state == PLAYER_PAUSED) p_err = PLAYER_ERR_NO_HEADPHONES;
}
bool player_play(const char *list, uint32_t pos, bool shuffle)
{
    snprintf(p_list, sizeof p_list, "%s", list);
    p_pod = !strcmp(list, POD_LIST_SPEC); p_shuf = shuffle;
    p_file_list = list[0] && list[0] != '@';
    p_count = p_pod ? n_pods : 12;
    load(pos); return true;
}
bool player_resume_last(void) { return player_play("Focus.m3u", 3, false); }
void player_toggle_pause(void)
{
    if (p_state == PLAYER_PLAYING) p_state = PLAYER_PAUSED;
    else if (p_state == PLAYER_PAUSED) { if (!player_output_allowed()) { p_err = PLAYER_ERR_NO_HEADPHONES; p_seq++; return; } p_state = PLAYER_PLAYING; }
    p_seq++;
}
void player_next(void) { n_skip++; if (p_track + 1 < p_count) load(p_track + 1); }
void player_prev(void) { n_skip++; if (p_track) load(p_track - 1); }
bool player_seek_rel(int32_t d) { n_seek_rel++; seek_rel_sum += d; p_pos = (uint32_t)((int32_t)p_pos + d < 0 ? 0 : (int32_t)p_pos + d); p_seq++; return true; }
uint32_t player_art_key(void) { return p_has_art ? p_art_key : 0; }
void player_stop(void) { p_state = PLAYER_STOPPED; p_seq++; }
uint8_t player_volume_step(void) { return (uint8_t)((cfg.volume * 16u + 50u) / 100u); }
uint32_t player_skipped(void) { return 2; }
void player_volume_delta(int8_t d)
{
    int s = player_volume_step() + d;
    s = s < 0 ? 0 : s > 16 ? 16 : s;
    cfg.volume = (uint8_t)((s * 100 + 8) / 16);
}
player_state_t player_state(void) { return p_state; }
const track_tags_t *player_tags(void) { return &p_tags; }
const uint8_t *player_art(void) { return p_has_art ? p_art : NULL; }
const player_timing_t *player_timing(void) { static player_timing_t t = { 1, 6, 9, 31 }; return &t; }
bool player_reload_art(void) { return false; }
uint32_t player_pos_ms(void) { return p_pos; }
uint32_t player_len_ms(void) { return p_len; }
const char *player_playlist_file(void) { return p_list; }
bool player_shuffled(void) { return p_shuf; }
uint32_t player_seq(void) { return p_seq; }
uint32_t player_track_seq(void) { return p_tseq; }
player_err_t player_take_error(void) { player_err_t e = p_err; p_err = PLAYER_ERR_NONE; return e; }
bool player_output_allowed(void) { return !cfg.hp_detect || hp_in; }
uint32_t player_queue_count(void) { return p_state == PLAYER_STOPPED ? 0 : p_count - p_track - 1; }
bool player_queue_title(uint32_t n, char *b, uint32_t l)
{
    uint32_t pos = p_track + 1 + n;
    if (p_pod) { char path[256]; if (!podcast_entry(pos, path, sizeof path)) return false; podcast_name(path, b, l); return true; }
    snprintf(b, l, "%s", k_songs[(pos * 5 + 4) % N(k_songs)]); return true;
}
bool player_jump(uint32_t n) { n_jump++; load(p_track + 1 + n); return true; }
void player_set_loop(bool on) { cfg.repeat = on ? 2 : 0; p_seq++; }
bool player_loop(void) { return cfg.repeat == 2; }
bool player_can_remove(void) { return p_state != PLAYER_STOPPED && p_file_list; }
bool player_remove_current(void) { n_removed++; p_count--; load(p_track); return true; }
bool player_is_podcast(void) { return p_pod && p_state != PLAYER_STOPPED; }
void player_speed_changed(void) { p_seq++; }
void player_timer_set(uint8_t m) { p_timer = m; if (m) cfg.timer_min = m; p_seq++; }
uint8_t player_timer_minutes(void) { return p_timer; }

/* ---- the rest ---- */
static usb_state_t usb = USB_OFF;
usb_state_t usb_app_state(void) { return usb; }
bool usb_app_busy(void) { return usb == USB_MSC; }
bool usb_app_storage_owned(void) { return usb == USB_MSC; }
const char *power_timeout_label(uint8_t i) { static const char *k[] = { "2 min", "5 min", "10 min", "30 min", "1 hour", "never" }; return k[i < 6 ? i : 2]; }
void fuelgauge_enable(bool on, uint16_t mah) { (void)on; (void)mah; }
int fuelgauge_percent(void) { return cfg.fuel_gauge ? 72 : -1; }
fwu_event_t fwu_poll(void) { return FWU_EVT_NONE; }
const char *fwu_running_version(void) { return FW_VERSION; }
bool fwu_previous(char *v, uint32_t l) { snprintf(v, l, "2.6.7"); return true; }
uint32_t fwu_list(fwu_file_t *o, uint32_t max) { (void)max; snprintf(o[0].name, sizeof o[0].name, "eink_mp3_v2.7.1_beta.bin"); snprintf(o[0].version, sizeof o[0].version, "2.7.1"); snprintf(o[1].name, sizeof o[1].name, "display_test_v0.2.1.bin"); snprintf(o[1].version, sizeof o[1].version, "dt-0.2.1"); return 2; }
bool fwu_install(const char *n, fwu_progress_cb cb, const char **e) { (void)n; (void)cb; *e = "sim"; return false; }
bool fwu_switch_previous(const char **e) { *e = "sim"; return false; }
void diag_note_reset(diag_reset_t k) { (void)k; }
void diag_wd_hold(bool h) { (void)h; }
uint32_t diag_stack_peak(void) { return 14000; }
void diag_summary(char *b, int l) { snprintf(b, l, "power on"); }
bool npm1300_set_charge_current(uint16_t ma) { (void)ma; return true; }
bool npm1300_set_no_ntc(bool n) { (void)n; return true; }
const char *npm1300_charger_state(void) { return "no USB"; }
bool npm1300_charging(void) { return false; }
bool npm1300_battery_present(void) { return true; }
uint8_t npm1300_battery_percent(void) { return 72; }
bool npm1300_vbat_mv(uint16_t *mv) { *mv = 3920; return true; }
bool npm1300_die_temp_c(int16_t *d) { *d = 27; return true; }
bool cs43131_headphones_present(void) { return hp_in; }
uint32_t pipe_out_rate(void) { return 48000; }
bool pipe_bit_perfect(void) { return true; }
static bool press_mode = true;
void buttons_press_mode(bool a) { press_mode = a; }

/* ---- scripting ---- */
static void poll(void) { now_ms += 20; ui_poll(); }
static void key(btn_id_t id, btn_event_type_t t) { btn_event_t e = { id, t, now_ms }; ui_handle_button(&e); poll(); }
#define SEL()   key(BTN_SW1, BTN_EV_SHORT)
#define BACK()  key(BTN_SW1, BTN_EV_DOUBLE)
#define DOWN()  key(BTN_SW2, BTN_EV_SHORT)
#define UP()    key(BTN_SW3, BTN_EV_SHORT)
#define HOLDP() key(BTN_SW1, BTN_EV_LONG)
#define CHORD() key(BTN_SW2, BTN_EV_CHORD)
static void downs(int n) { while (n--) DOWN(); }

static int shot_n;
static void shot_now(const char *name)
{
    char path[160];
    snprintf(path, sizeof path, "out/%02d_%s.raw", ++shot_n, name);
    FILE *f = fopen(path, "wb");
    for (int i = 0; i < 40000; i++) {
        int x = i % 200, y = i / 200, v = (fb[i / 8] & (0x80 >> (i % 8))) ? 255 : 0;
        if (g_on && g_pk && x >= g_x && x < g_x + g_w && y >= g_y && y < g_y + g_h) {
            int k = (y - g_y) * (g_w / 4) + (x - g_x) / 4;
            v = 255 - 85 * ((g_pk[k] >> (2 * ((x - g_x) & 3))) & 3);
        }
        fputc(v, f);
    }
    fclose(f);
}
static void shot(const char *name) { poll(); shot_now(name); }
/* Row the cursor is on = the row whose pixels differ most from a plain row is hard to read back;
 * the checks below use behaviour (what SELECT does) instead. */
static bool title_is(const char *want)
{
    /* the status-bar title is drawn from screen_title(); compare via a fresh render of the text */
    static uint8_t a[5000]; memcpy(a, fb, 5000);
    gfx_fill_rect(0, 0, 100, 19, GFX_WHITE); gfx_text(&font_ui11, 4, 3, want, GFX_BLACK);
    bool same = !memcmp(a, fb, 25 * 19 / 2);   /* left half of the bar, top rows */
    memcpy(fb, a, 5000);
    return same;
}

int main(void)
{
    gfx_set_invert(false);
    ui_splash();                               shot_now("splash");
    ui_init(true, true);
    poll();                                    shot("main_menu");
    CHECK(title_is("PaperMP3"), "main title");

    /* wrap-around: up from the first row lands on Device settings, down from it on the first */
    UP();                                      shot("main_menu_wrapped_to_bottom");
    SEL();   CHECK(title_is("Device settings"), "wrap up -> last row");
    BACK();  DOWN(); SEL();                    /* wraps to "Last played" -> resumes */
    CHECK(p_state == PLAYER_PLAYING && title_is(p_tags.artist), "wrap down -> first row (Last played)");
    BACK();
    /* a held key stops at the end instead of wrapping */
    for (int i = 0; i < 20; i++) key(BTN_SW2, BTN_EV_REPEAT);
    SEL();   CHECK(title_is("Device settings"), "held key must stop on the last row");
    BACK();  player_stop(); poll();

    /* highlight styles on the main menu */
    static const char *hl[] = { "invert", "bold", "arrow", "bar", "frame" };
    for (int h = 0; h < HL_COUNT; h++) {
        cfg.highlight = (uint8_t)h;
        for (int i = 0; i < 20; i++) key(BTN_SW3, BTN_EV_REPEAT);   /* top */
        downs(2);
        char n[40]; snprintf(n, sizeof n, "highlight_%s", hl[h]); shot(n);
    }
    cfg.highlight = HL_BOLD; cfg.text_size = 2; UP(); shot("highlight_bold_large_text");
    cfg.highlight = HL_ARROW; cfg.text_size = 1; DOWN(); shot("highlight_arrow_medium_text");
    cfg.text_size = 0; cfg.highlight = HL_INVERT;
    cfg.dark_mode = true; gfx_set_invert(true); DOWN(); UP(); shot("main_menu_dark");
    cfg.dark_mode = false; gfx_set_invert(false);

    /* playlists */
    for (int i = 0; i < 20; i++) key(BTN_SW3, BTN_EV_REPEAT);
    DOWN(); SEL();                             shot("playlists");
    CHECK(title_is("Playlists"), "Playlists is the second row");
    DOWN(); SEL();                             shot("playlist_focus");
    downs(3); SEL();                           shot("now_playing");
    CHECK(p_state == PLAYER_PLAYING && !strcmp(p_list, "Focus.m3u") && p_track == 1, "play from playlist");
    CHECK(!press_mode, "Now Playing must decide on release (skip chord)");

    /* quick menu by the skip-key chord; hold-play does nothing in this mode */
    HOLDP(); CHECK(title_is(p_tags.artist), "hold play must not open the quick menu (skip-keys mode)");
    CHORD();                                   shot("quick_menu");
    CHECK(title_is(p_tags.title), "chord opens the quick menu");
    CHECK(p_state == PLAYER_PLAYING, "music keeps playing under the quick menu");
    /* sleep timer -> duration list -> back on the song with the mark in the bar */
    SEL();                                     shot("sleep_timer_pick");
    CHECK(title_is("Sleep timer"), "timer list");
    SEL();   CHECK(p_timer == 20, "timer preset 20 min, got %u", p_timer);
    now_ms += 5000; poll();                    shot("now_playing_timer_set");
    CHECK(title_is(p_tags.artist), "back on the song after choosing a time");
    /* loop */
    CHORD(); downs(1); SEL();                  /* Remove from playlist: confirm screen */
    shot("remove_confirm");
    CHECK(title_is("Remove song"), "remove asks first");
    SEL();   CHECK(n_removed == 0 && title_is(p_tags.title), "short press must cancel the removal");
    SEL(); HOLDP();                            /* cursor is back on Remove */
    CHECK(n_removed == 1, "hold play removes");
    now_ms += 5000; poll();
    CHECK(title_is(p_tags.artist), "after removal: the next song");
    CHORD(); downs(2); SEL();                  shot("quick_menu_loop_on");
    CHECK(cfg.repeat == 2, "loop song");
    BACK();                                    shot("now_playing_loop_timer_shuffle");
    /* the queue: scroll past the fixed rows, pick the third upcoming song */
    CHORD(); downs(3);                         /* over the UP NEXT header onto the first song */
    shot("quick_menu_queue");
    downs(2);
    uint32_t before = p_track; unsigned qn = player_queue_count();
    SEL();
    CHECK(n_jump == 1 && p_track == before + 3, "queue jump: track %u -> %u", (unsigned)before, (unsigned)p_track);
    CHECK(title_is(p_tags.artist), "queue pick leaves the quick menu for the new song");
    CHORD(); CHECK(player_queue_count() == qn - 3, "queue restarts after the picked song");
    shot("quick_menu_after_jump");
    /* song ends by itself while the menu is open: the menu stays, the queue shortens */
    player_next(); poll();
    CHECK(title_is(p_tags.title), "menu stays open over a track change");
    BACK(); BACK();                            shot("back_in_playlist");

    /* hold-play as the trigger */
    cfg.quick_key = QK_HOLD_PLAY;
    key(BTN_SW2, BTN_EV_SHORT); SEL();         /* some song */
    CHORD(); CHECK(title_is(p_tags.artist), "chord must not open the menu in hold-play mode");
    HOLDP(); CHECK(title_is(p_tags.title), "hold play opens the quick menu");
    BACK(); cfg.quick_key = QK_SKIPS;
    player_timer_set(0); cfg.repeat = 0;

    /* headphone gate */
    hp_in = false;
    SEL(); now_ms += 100; poll();              /* pause */
    SEL();                                     shot("now_playing_no_headphones");
    CHECK(p_state == PLAYER_PAUSED, "play with the jack empty must stay paused");
    hp_in = true; SEL(); CHECK(p_state == PLAYER_PLAYING, "plays once headphones are in");
    now_ms += 5000; poll();
    BACK(); BACK(); BACK();

    /* library */
    for (int i = 0; i < 20; i++) key(BTN_SW3, BTN_EV_REPEAT);
    downs(3); SEL();                           shot("music");
    BACK(); DOWN(); SEL();                     shot("albums");
    SEL();                                     shot("album");
    BACK(); BACK(); DOWN(); SEL();             shot("artists");
    BACK();

    /* podcasts */
    DOWN(); SEL();                             shot("podcasts");
    CHECK(title_is("Podcasts"), "Podcasts row");
    DOWN(); SEL();                             shot("now_playing_podcast");
    CHECK(p_pod && p_track == 1, "episode chosen directly (no Shuffle/Play rows)");
    CHORD();                                   shot("quick_menu_podcast");
    SEL(); CHECK(cfg.pod_speed == 2, "speed row is first for podcasts");
    SEL(); SEL();                              shot("quick_menu_podcast_speed");
    BACK(); shot("now_playing_podcast_speed");
    BACK(); BACK(); player_stop(); poll();

    /* device settings: every page (2.9.1: developer rows hidden) */
    for (int i = 0; i < 20; i++) key(BTN_SW2, BTN_EV_REPEAT);
    SEL();                                     shot("device_settings_1");
    /* cursor starts on the first item, not on the DISPLAY header */
    SEL(); CHECK(cfg.highlight == HL_BOLD, "first selectable row is Highlight"); cfg.highlight = HL_INVERT;
    int page = 1; char nm[40];
    for (int i = 0; i < 21; i++) {             /* 22 items: ends on About */
        DOWN();
        if (i == 5 || i == 10 || i == 15) { snprintf(nm, sizeof nm, "device_settings_%d", ++page); shot(nm); }
    }
    shot("device_settings_last");
    UP(); UP(); SEL();                         /* About, Firmware, Rebuild library */
    CHECK(m_lib_wants == false && title_is("Device settings"), "Rebuild library row (no Power lab above About)");
    for (int i = 0; i < 40; i++) key(BTN_SW2, BTN_EV_REPEAT);
    SEL();                                     shot("about");
    CHECK(title_is("About"), "About is the last row without developer mode");
    /* 2.9.1: developer mode = hold skip + back 3 s (Android style toasts) */
    m_chord = 1200; poll();                    shot("developer_countdown");
    CHECK(!cfg.dev_mode, "developer mode too early");
    m_chord = 3000; poll();                    shot("developer_on");
    CHECK(cfg.dev_mode, "3 s hold did not enable developer mode");
    m_chord = 0; poll();
    m_chord = 1000; poll();                    shot("developer_already");
    m_chord = 3200; poll();                    shot("easter_egg");
    CHECK(title_is("Inkblot"), "3 s hold in developer mode on About: easter egg");
    m_chord = 0; poll();
    DOWN();                                    shot("easter_egg_zoom");
    BACK(); CHECK(title_is("About"), "back from the egg");
    BACK(); DOWN(); DOWN();                    /* About, Developer mode, wraps to Highlight */
    SEL(); CHECK(cfg.highlight == HL_BOLD, "settings wrap skips the header row"); cfg.highlight = HL_INVERT;
    downs(4); SEL();                           /* 2.9.0: Art grayscale */
    CHECK(!cfg.art_gray && !g_on, "Art grayscale row toggles the gray drive");
    SEL(); CHECK(cfg.art_gray && g_on, "Art grayscale toggles back");
    downs(2); SEL();                           shot("ink_strength");   /* developer row */
    BACK();
    /* 2.8.0: Playback > Headphones (HV_EN) */
    downs(6); SEL();                           /* from Ink: Halo, EQ, Gapless, Repeat, HP detect, Headphones */
    CHECK(cfg.hp_highz, "Headphones row toggles high-Z (row moved?)");
    shot("device_settings_headphones_highz");
    SEL(); CHECK(!cfg.hp_highz, "Headphones row toggles back");
    now_ms += 5000; poll();                    /* let the toast go */
    /* 2.8.0: System > Power lab (developer) */
    for (int i = 0; i < 40; i++) key(BTN_SW2, BTN_EV_REPEAT);       /* Developer mode (last) */
    shot("device_settings_developer");
    UP(); UP(); UP(); SEL();                   /* About, Firmware, Power lab             */
    CHECK(title_is("Power lab"), "Power lab opens from System");
    shot("powerlab_1");
    uint16_t m0 = cfg.lab_mask;
    SEL(); CHECK(cfg.lab_mask == (m0 ^ 1u), "first row toggles light sleep"); CHECK(n_lab_changes == 1, "lab change logged");
    SEL(); CHECK(cfg.lab_mask == m0, "toggles back");
    pl_quarantine(PL_CLK_CRUISE); poll();
    downs(PL_CLK_CRUISE); poll();              shot("powerlab_quarantined");
    SEL(); CHECK(!quar && pl_on(PL_CLK_CRUISE), "choosing a quarantined feature brings it back");
    for (int i = 0; i < 10; i++) DOWN();
    shot("powerlab_2");
    for (int i = 0; i < 9; i++) DOWN();
    shot("powerlab_3");
    for (int i = 0; i < 9; i++) DOWN();
    shot("powerlab_4");
    for (int i = 0; i < 60; i++) key(BTN_SW2, BTN_EV_REPEAT);
    shot("powerlab_last");
    BACK(); CHECK(title_is("Device settings"), "back from Power lab");
    /* developer mode off from its own row: Power lab hidden again */
    for (int i = 0; i < 40; i++) key(BTN_SW2, BTN_EV_REPEAT);
    SEL(); CHECK(!cfg.dev_mode, "Developer mode row turns it off");
    now_ms += 5000; poll();
    for (int i = 0; i < 40; i++) key(BTN_SW2, BTN_EV_REPEAT);
    SEL(); CHECK(title_is("About"), "developer rows still shown after turning it off");
    BACK();
    BACK();

    /* 2.9.1: library update screen - appears by itself, keys do nothing, playback parked */
    m_lib_wants = m_lib_busy = true; poll();   shot("library_update");
    CHECK(title_is("Library") && m_park == 1, "update screen / park");
    SEL(); BACK(); key(BTN_SW1, BTN_EV_LONG); key(BTN_SW5, BTN_EV_SHORT);
    CHECK(title_is("Library") && cfg.volume == 40, "keys must do nothing on the update screen");
    usb = USB_PROMPT; ui_show_usb_prompt(); poll();
    CHECK(title_is("Library"), "USB prompt must wait for the update");
    m_lib_wants = m_lib_busy = false; poll();
    CHECK(m_unpark == 1 && !m_lib_excl, "unpark / exclusive released");
    shot("after_library_update");
    now_ms += 5000; poll();
    CHECK(title_is("USB connected"), "deferred USB prompt after the update");
    usb = USB_OFF; ui_close_usb_prompt(); ui_usb_mode_changed(); poll();
    now_ms += 5000; poll();

    /* usb */
    usb = USB_PROMPT; ui_show_usb_prompt();    shot("usb_prompt");
    DOWN(); CHECK(title_is("USB connected"), "prompt: 2 rows");
    SEL();  CHECK(ui_usb_choice() == UI_USB_CHARGE, "second row is Charge only (no USB DAC)");
    usb = USB_MSC; ui_usb_mode_changed();      shot("usb_storage");
    usb = USB_OFF; ui_usb_mode_changed(); poll();

    /* 3.0.0: the library check report comes up after an update; only OK leaves */
    memset(&m_rep, 0, sizeof m_rep);
    m_rep.songs = 1243; m_rep.fail[LIB_R_ALAC] = 8; m_rep.fail[LIB_R_FRAG] = 4;
    m_rep.fail[LIB_R_MEMORY] = 1; m_rep.over_songs = 84; m_rep.path_long = 2;
    m_rep.he_aac = 3; m_rep.organised = 310;
    m_rep_pending = true;
    m_lib_wants = m_lib_busy = true; poll(); m_lib_wants = m_lib_busy = false; poll();
    now_ms += 5000; poll();                    /* the "Library updated" toast */
    shot("library_check");
    CHECK(title_is("Library check"), "check report after a library update");
    BACK(); key(BTN_SW1, BTN_EV_LONG); key(BTN_SW3, BTN_EV_SHORT);
    CHECK(title_is("Library check") && m_rep_pending, "only OK leaves the report");
    DOWN();                                    shot("library_check_files");
    DOWN();                                    shot("library_check_files_2");
    SEL(); now_ms += 5000; poll();
    CHECK(!m_rep_pending && !title_is("Library check"), "OK acknowledges the report");

    /* 3.0.0: a card with no file system: format offered, hold play to format */
    m_nofs = true; m_nofs_seq++; poll(); now_ms += 5000; poll();
    shot("format_offer");
    CHECK(title_is("SD card"), "format offered for a card with no file system");
    DOWN(); now_ms += 5000; poll();
    CHECK(!title_is("SD card") && m_formatted == 0, "any other key cancels the format");
    m_nofs_seq++; poll(); HOLDP();
    CHECK(m_formatted == 1, "holding play formats");

    /* 3.0.0: menu <-> Now Playing is a clean (flashing) refresh            */
    {
        unsigned f0 = n_full;
        key(BTN_SW1, BTN_EV_LONG);             /* resume: menu -> Now Playing */
        now_ms += 2000; poll();
        CHECK(n_full > f0, "menu -> song: full refresh");
        unsigned f1 = n_full;
        BACK(); now_ms += 2000; poll();
        CHECK(n_full > f1, "song -> menu: full refresh");
    }

    /* 3.1.0: the next song with the same cover (an album played through)
     * is a partial update; a new cover still gets the clean refresh       */
    {
        key(BTN_SW1, BTN_EV_LONG); now_ms += 2000; poll();        /* song 3, album 2 */
        unsigned f0 = n_full;
        player_next(); now_ms += 2000; poll();                   /* song 4, album 2 */
        CHECK(n_full == f0, "same cover: no clean refresh between songs");
        shot("np_same_album_next");
        player_next(); player_next(); now_ms += 2000; poll();    /* song 6, album 3 */
        CHECK(n_full > f0, "new cover: clean refresh");
        cfg.dark_mode = true; gfx_set_invert(true);
        player_next(); now_ms += 2000; poll();                   /* redrawn dark */
        shot("np_dark_mode_art");
        cfg.dark_mode = false; gfx_set_invert(false);
        player_next(); now_ms += 2000; poll();
        BACK(); now_ms += 2000; poll();
    }
    /* 3.1.0: dark mode leaves the album art as it is (both drives)        */
    {
        make_art(7);
        static uint8_t a[5000], b[5000], ga[36 * 144], gb[36 * 144];
        gfx_set_invert(false); gfx_clear(GFX_WHITE);
        gfx_blit_gray_dither(32, 32, ART_SIZE, ART_SIZE, p_art); memcpy(a, fb, 5000);
        gfx_gray_view(ga, 28, 28, 144, 144, 32, 32, ART_SIZE, p_art);
        gfx_set_invert(true); gfx_clear(GFX_WHITE);
        gfx_blit_gray_dither(32, 32, ART_SIZE, ART_SIZE, p_art); memcpy(b, fb, 5000);
        gfx_gray_view(gb, 28, 28, 144, 144, 32, 32, ART_SIZE, p_art);
        int diff_art = 0, diff_bg = 0;
        for (int y = 0; y < 200; y++) for (int x = 0; x < 200; x++) {
            int o = y * 25 + x / 8, m = 0x80 >> (x & 7);
            bool in = x >= 32 && x < 32 + ART_SIZE && y >= 32 && y < 32 + ART_SIZE;
            if ((a[o] & m) != (b[o] & m)) { if (in) diff_art++; else diff_bg++; }
        }
        CHECK(diff_art == 0, "dark mode changed %d art pixels (1-bit drive)", diff_art);
        CHECK(diff_bg > 10000, "dark mode no longer inverts the screen around the art");
        int gdiff = 0;
        for (int y = 4; y < 4 + ART_SIZE; y++) for (int x = 4; x < 4 + ART_SIZE; x++) {
            int sh = (x & 3) * 2, o = y * 36 + x / 4;
            if (((ga[o] >> sh) & 3) != ((gb[o] >> sh) & 3)) gdiff++;
        }
        CHECK(gdiff == 0, "dark mode changed %d art pixels (grayscale drive)", gdiff);
        gfx_set_invert(cfg.dark_mode);
    }
    /* 3.1.0: an episode: skip = +30 s, back = -10 s, never another episode */
    {
        player_play(POD_LIST_SPEC, 1, false); now_ms += 2000; poll();
        key(BTN_SW1, BTN_EV_LONG); now_ms += 2000; poll();
        unsigned sk = n_skip, tr = p_track;
        key(BTN_SW2, BTN_EV_SHORT); key(BTN_SW2, BTN_EV_SHORT); key(BTN_SW3, BTN_EV_SHORT);
        CHECK(n_seek_rel == 3 && seek_rel_sum == 50000, "podcast keys: %u jumps, sum %d", n_seek_rel, (int)seek_rel_sum);
        CHECK(n_skip == sk && p_track == tr, "podcast keys must not change episode");
        shot("np_podcast");
        BACK(); now_ms += 2000; poll();
    }

    printf("%d screens, %u full + %u partial refreshes\n", shot_n, n_full, n_partial);
    printf(fails ? "UI SIM FAILED (%d)\n" : "UI SIM PASSED\n", fails);
    return fails != 0;
}
