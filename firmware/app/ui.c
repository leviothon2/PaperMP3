/**
 * @file    ui.c
 * @brief   Menus, library browser, now-playing, EQ and firmware screens for
 *          the 200x200 e-ink.
 *
 * Layout rules:
 *   - lists: one item per row; the row font and height follow Settings >
 *     Text size (small 17 px text / 30 px rows = 6 rows, medium 21/36 = 5,
 *     large 25/45 = 4). Lists turn a page at a time.
 *   - status bar: text inline with the battery icon. On Now Playing the
 *     text is the ARTIST; right-aligned icon cluster:
 *     [pause] [shuffle] [battery %] [charging bolt] [battery].
 *     The percentage appears only with the fuel gauge enabled.
 *     A "toast" (short message, 4 s) temporarily replaces the text.
 *   - main menu: playlists, Shuffle all, Music, Artists, Albums, Settings.
 *   - song lists of a playlist, artist or album start with "Shuffle" and
 *     "Play", then a bold line, then the songs (or albums). "Music" is the
 *     plain A-Z list of every song.
 *   - Now Playing: album art (120x120, dithered) centred, one title row
 *     beneath, transport strip at the bottom.
 *
 * Refresh policy: screens mark themselves dirty; ui_poll() coalesces and
 * issues at most one panel refresh per lap - full, whole-panel partial,
 * or windowed partial (battery, progress bar, status bar).
 *
 * Change detection: the player, settings (card mounts), USB, library and
 * firmware-update modules expose counters/state; ui_poll() compares them
 * every lap.
 */
#include "ui.h"
#include "player.h"
#include "playlist.h"
#include "library.h"
#include "settings.h"
#include "usb_app.h"
#include "power.h"
#include "fuelgauge.h"
#include "fwupdate.h"
#include "diag.h"
#include "board.h"
#include "../audio/eq.h"
#include "../audio/audio_pipeline.h"
#include "../drivers/gfx.h"
#include "../drivers/eink.h"
#include "../drivers/npm1300.h"
#include "../drivers/cs43131.h"
#include "../assets/font.h"
#include "stm32u5xx_hal.h"

#include <stdio.h>
#include <string.h>

/* ---- screens ------------------------------------------------------------- */

typedef enum {
    SCR_MENU_MAIN, SCR_MENU_SETTINGS,
    SCR_SETTING_ADJUST,             /* contrast / anim speed "folder"     */
    SCR_NOW_PLAYING, SCR_USB_PROMPT,
    SCR_USB_ACTIVE,                 /* storage / DAC running: player off  */
    SCR_BROWSE,                     /* library + playlist lists           */
    SCR_EQ,
    SCR_FIRMWARE, SCR_FW_CONFIRM,
    SCR_ERROR,                      /* boot problem (no card, codec)       */
} screen_t;

typedef enum {
    B_MUSIC, B_ARTISTS, B_ALBUMS,   /* top-level library lists            */
    B_ARTIST, B_ALBUM,              /* one artist / one album             */
    B_PLAYLIST,                     /* one /Playlists file                */
} browse_t;

#define STATUS_H    20
#define HDR_ROWS    2               /* "Shuffle", "Play" before the line  */

/* status-bar right-aligned icon cluster                                   */
#define BATT_X      172
#define BATT_Y      4

#define ART_X       40
#define ART_Y       24

/* Now Playing (2.6.5): one gap everywhere - the blank rows between the
 * status-bar rule and the art frame (3 px). The transport strip sits at
 * the bottom with the same gap below it; the title sits the same gap
 * above the bar. There's no elapsed-time counter (it changed every
 * redraw and ghosted); the bar runs from the left edge to the track
 * length, which only changes with the track.                             */
#define NP_GAP      (ART_Y - 1 - STATUS_H)
#define TR_BAR_X    4
#define TR_BAR_H    12
#define TR_BAR_Y    (200 - NP_GAP - TR_BAR_H)
#define TR_Y        (TR_BAR_Y - 1)          /* strip top (partial window) */
#define NP_TEXT_BOT (TR_BAR_Y - NP_GAP)     /* first row below the title  */
#define NP_TEXT_TOP (ART_Y + ART_SIZE + 1 + NP_GAP)   /* below the frame  */

/* Volume indicator (2.6.5): replaces the status-bar title while the
 * volume keys are in use; hidden once no key has been pressed for this. */
#define VOL_SHOW_MS 3000u

#define TOAST_MS            4000u
#define PANEL_IDLE_SLEEP_MS 15000u

static screen_t s_scr = SCR_MENU_MAIN;
static screen_t s_return_scr = SCR_MENU_MAIN;   /* after the USB prompt   */
static screen_t s_np_return  = SCR_MENU_MAIN;   /* back from Now Playing  */
static bool     s_dirty, s_want_full, s_force_partial, s_status_tick;
static bool     s_want_real_full;           /* contrast preview: a full   */
static uint32_t s_partials_since_full;
static uint32_t s_last_refresh;
static bool     s_codec_ok = true;
static const char *s_err_msg;

static uint32_t s_seen_player_seq, s_seen_track_seq, s_seen_mount_seq;

/* list state of the current screen                                        */
static int  s_sel, s_top;
static int  s_main_sel, s_main_top;             /* kept while browsing    */
static playlist_desc_t s_lists[PL_MAX_LISTS];
static uint32_t s_nlists;

/* browse navigation stack                                                 */
typedef struct { browse_t kind; uint16_t param; int16_t sel, top; } nav_t;
#define NAV_MAX 4
static nav_t    s_nav[NAV_MAX];
static int      s_nav_n;
static lib_artist_t s_cur_artist;
static lib_album_t  s_cur_album;
static lib_state_t  s_seen_lib_state;
static uint8_t      s_seen_lib_pct;
static uint32_t     s_lib_draw_t;

static int s_adj_item;
static int s_eq_band;

/* firmware screens                                                        */
static fwu_file_t s_fw_files[FWU_MAX_FILES];
static uint32_t   s_fw_nfiles;
static char       s_fw_prev[20];
static bool       s_fw_prev_ok;
static int        s_fw_action;              /* -1 previous, else file idx  */

/* battery status cache                                                    */
static uint8_t  s_batt_pct = 50;
static int      s_batt_shown_pct = -1;      /* number in the status bar    */
static bool     s_batt_chg;
static bool     s_batt_absent;
static uint8_t  s_absent_votes;
static uint32_t s_batt_last_poll;
static uint32_t s_batt_last_draw;
static bool     s_batt_tick;

static int      s_np_last_fill = -1;
static bool     s_vol_shown;
static uint32_t s_btn_last;
static uint32_t s_np_last_draw;
static bool     s_np_tick;

static char     s_toast[32];
static uint32_t s_toast_until;

static ui_usb_choice_t s_usb_choice = UI_USB_ASK;
static int s_usb_sel;

static const uint16_t k_partial_budget[3] = { 8, 30, 120 };

static void go(screen_t scr)
{
    s_scr = scr;
    s_dirty = s_want_full = true;
}

/* ---- text size --------------------------------------------------------------- */

static const font_t *list_font(void)
{
    switch (settings_get()->text_size) {
    case 1:  return &font_ui17;
    case 2:  return &font_ui21;
    default: return &font_ui14;
    }
}
static int row_h(void)
{
    static const uint8_t h[3] = { 30, 36, 45 };
    uint8_t t = settings_get()->text_size;
    return h[t < 3 ? t : 0];
}
static int vis_rows(void) { return (200 - STATUS_H) / row_h(); }

/* ---- toast ----------------------------------------------------------------------- */

static bool toast_active(void)
{
    return s_toast[0] && (int32_t)(s_toast_until - HAL_GetTick()) > 0;
}

void ui_toast(const char *msg)
{
    strncpy(s_toast, msg, sizeof s_toast - 1);
    s_toast[sizeof s_toast - 1] = '\0';
    s_toast_until = HAL_GetTick() + TOAST_MS;
    s_status_tick = true;
}

/* ---- status bar --------------------------------------------------------------------- */

static const char *browse_title(void);

static const char *screen_title(void)
{
    switch (s_scr) {
    case SCR_MENU_MAIN:      return "e.player";
    case SCR_MENU_SETTINGS:
    case SCR_SETTING_ADJUST: return "Settings";
    case SCR_NOW_PLAYING:    return player_tags()->artist[0] ? player_tags()->artist
                                                             : "Now playing";
    case SCR_USB_PROMPT:     return "USB connected";
    case SCR_USB_ACTIVE:     return usb_app_storage_owned() ? "USB storage" : "USB DAC";
    case SCR_BROWSE:         return browse_title();
    case SCR_EQ:             return "Equaliser";
    case SCR_FIRMWARE:
    case SCR_FW_CONFIRM:     return "Firmware";
    case SCR_ERROR:          return "e.player";
    }
    return "";
}

/* Left edge of the battery cluster (percentage text included).           */
static int batt_cluster_x(void)
{
    int x = BATT_X - GFX_BATT_BOLT_W - 2;
    if (s_batt_shown_pct >= 0 && !s_batt_absent) {
        char t[12];
        snprintf(t, sizeof t, "%d%%", s_batt_shown_pct);
        x -= gfx_text_width(&font_ui11, t) + 2;
    }
    return x;
}

static void draw_battery(void)
{
    int x0 = BATT_X - GFX_BATT_BOLT_W - 2 - 30;     /* room for "100%"    */
    gfx_fill_rect(x0, 0, 200 - x0, STATUS_H - 1, GFX_WHITE);
    gfx_battery_icon(BATT_X, BATT_Y, s_batt_pct, s_batt_chg && !s_batt_absent,
                     s_batt_absent);
    if (s_batt_shown_pct >= 0 && !s_batt_absent) {
        char t[12];
        snprintf(t, sizeof t, "%d%%", s_batt_shown_pct);
        int w = gfx_text_width(&font_ui11, t);
        gfx_text(&font_ui11, BATT_X - GFX_BATT_BOLT_W - 2 - w, 3, t, GFX_BLACK);
    }
}

/* Speaker glyph (11 x 10, rows y..y+9) + level bar.                      */
static void draw_volume(int x, int y, int max_w)
{
    gfx_fill_rect(x, y + 3, 3, 4, GFX_BLACK);                /* body      */
    for (int k = 0; k < 4; k++) {                            /* cone      */
        int top = y + 2 - (k < 3 ? k : 2);
        gfx_vline(x + 3 + k, top, 10 - 2 * (top - y), GFX_BLACK);
    }
    int bw = max_w - 12;
    if (bw > 80) bw = 80;
    if (bw > 20) gfx_progress_bar(x + 12, y, bw, GFX_BATT_H, settings_get()->volume, 100);
}

static void draw_status_bar(void)
{
    gfx_fill_rect(0, 0, 200, STATUS_H, GFX_WHITE);
    int cx = batt_cluster_x();
    int shuf_x  = cx - GFX_SHUF_W - 2;
    int pause_x = shuf_x - 14;
    if (s_vol_shown)
        draw_volume(4, BATT_Y, pause_x - 8 - 4);
    else
        gfx_text_ellipsis(&font_ui11, 4, 3, pause_x - 8,
                          toast_active() ? s_toast : screen_title(), GFX_BLACK);
    draw_battery();
    if (player_state() != PLAYER_STOPPED && player_shuffled())
        gfx_shuffle_icon(shuf_x, BATT_Y, GFX_BLACK);
    if (player_state() == PLAYER_PAUSED)
        gfx_text(&font_ui11, pause_x, 3, "||", GFX_BLACK);
    gfx_hline(0, STATUS_H - 1, 200, GFX_BLACK);
}

/* ---- generic list ---------------------------------------------------------------------- */

typedef void (*row_text_fn)(int idx, char *buf, int buf_len);

/* header = rows before the bold line (0 = none)                          */
static void draw_list(row_text_fn row_text, int count, int header)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar();

    const font_t *f = list_font();
    const int rh = row_h(), vr = vis_rows();
    if (s_sel >= count) s_sel = count ? count - 1 : 0;
    if (s_sel < 0) s_sel = 0;
    /* page-wise scrolling (less ghosting than shifting every row)        */
    if (s_sel >= s_top + vr || s_sel < s_top) s_top = (s_sel / vr) * vr;

    for (int r = 0; r < vr && s_top + r < count; r++) {
        int idx = s_top + r;
        int y = STATUS_H + r * rh;
        char txt[96];
        row_text(idx, txt, sizeof txt);
        gfx_text_ellipsis(f, 10, y + (rh - f->height) / 2, 178, txt, GFX_BLACK);
        if (idx == s_sel)
            gfx_invert_rect(0, y, 196, rh);
        else if (!(header && idx == header - 1))
            gfx_hline(10, y + rh - 1, 180, GFX_LIGHT);   /* separator     */
        if (header && idx == header - 1)                 /* the bold line  */
            gfx_fill_rect(0, y + rh - 3, 196, 3, GFX_BLACK);
    }
    if (count > vr) {
        gfx_fill_rect(197, STATUS_H, 3, 200 - STATUS_H, GFX_LIGHT);
        int bar_h = (vr * (200 - STATUS_H)) / count;
        if (bar_h < 6) bar_h = 6;
        int top = s_top < count - vr ? s_top : count - vr;
        int bar_y = STATUS_H + (top * (200 - STATUS_H - bar_h)) / (count - vr);
        gfx_fill_rect(197, bar_y, 3, bar_h, GFX_BLACK);
    }
}

static void status_bar_now(void)
{
    draw_status_bar();
    eink_refresh_partial_area(0, 0, 200, STATUS_H);
    s_partials_since_full++;
    s_last_refresh = HAL_GetTick();
    s_status_tick = false;
}

static void center_text(const font_t *f, int y, const char *s, gfx_color_t c)
{
    int w = gfx_text_width(f, s);
    gfx_text_ellipsis(f, w < 192 ? (200 - w) / 2 : 4, y, 192, s, c);
}

/* ---- playing ------------------------------------------------------------------------------ */

static void play_failed_toast(void)
{
    switch (player_take_error()) {
    case PLAYER_ERR_BUSY:   ui_toast("USB in use");          break;
    case PLAYER_ERR_OUTPUT: ui_toast("Audio output error");  break;
    default: ui_toast(settings_mounted() ? "No playable music" : "No SD card"); break;
    }
}

static void start_play(const char *list, uint32_t pos, bool shuffle)
{
    if (!list[0] && playlist_scan_needed() && settings_mounted()) {
        ui_toast("Scanning music...");
        status_bar_now();
    }
    screen_t from = s_scr;
    if (player_play(list, pos, shuffle)) {
        s_seen_player_seq = player_seq();
        s_seen_track_seq  = player_track_seq();
        s_np_last_fill = -1;
        s_np_return = from;
        go(SCR_NOW_PLAYING);
    } else {
        play_failed_toast();
        s_dirty = true;
    }
}

static void play_songs_az(uint32_t pos)
{
    char spec[24];
    snprintf(spec, sizeof spec, "@songs:%08lX", (unsigned long)library_sig());
    start_play(spec, pos, false);
}

static void play_range(uint32_t first, uint32_t n, uint32_t pos, bool shuffle)
{
    char spec[48];
    snprintf(spec, sizeof spec, "@range:%lu:%lu:%08lX", (unsigned long)first,
             (unsigned long)n, (unsigned long)library_sig());
    start_play(spec, pos, shuffle);
}

/* ---- main menu ------------------------------------------------------------------------------- */

enum { MAIN_SHUFFLE, MAIN_MUSIC, MAIN_ARTISTS, MAIN_ALBUMS, MAIN_SETTINGS, MAIN_EXTRA };
static int main_count(void) { return (int)s_nlists + MAIN_EXTRA; }

static void main_row(int idx, char *buf, int len)
{
    static const char *const k[MAIN_EXTRA] = {
        "Shuffle all", "Music", "Artists", "Albums", "Settings" };
    if (idx < (int)s_nlists) snprintf(buf, len, "%s", s_lists[idx].name);
    else snprintf(buf, len, "%s", k[idx - (int)s_nlists]);
}

static void browse_push(browse_t kind, uint16_t param);

static void main_activate(void)
{
    if (s_sel < (int)s_nlists) {
        browse_push(B_PLAYLIST, (uint16_t)s_sel);
        return;
    }
    switch (s_sel - (int)s_nlists) {
    case MAIN_SHUFFLE:  start_play("", 0, true);     break;
    case MAIN_MUSIC:    browse_push(B_MUSIC, 0);     break;
    case MAIN_ARTISTS:  browse_push(B_ARTISTS, 0);   break;
    case MAIN_ALBUMS:   browse_push(B_ALBUMS, 0);    break;
    case MAIN_SETTINGS:
        s_sel = s_top = 0;
        go(SCR_MENU_SETTINGS);
        break;
    }
}

/* ---- browse ----------------------------------------------------------------------------------- */

static nav_t *nav(void) { return &s_nav[s_nav_n - 1]; }

static bool browse_needs_lib(browse_t k) { return k != B_PLAYLIST; }

static void browse_load(void)
{
    nav_t *n = nav();
    if (n->kind == B_ARTIST) library_artist(n->param, &s_cur_artist);
    if (n->kind == B_ALBUM)  library_album(n->param, &s_cur_album);
    if (n->kind == B_PLAYLIST && n->param < s_nlists)
        playlist_browse_open(s_lists[n->param].file);
}

static void browse_push(browse_t kind, uint16_t param)
{
    if (s_scr == SCR_MENU_MAIN) { s_main_sel = s_sel; s_main_top = s_top; s_nav_n = 0; }
    else if (s_nav_n) { nav()->sel = (int16_t)s_sel; nav()->top = (int16_t)s_top; }
    if (s_nav_n >= NAV_MAX) s_nav_n = NAV_MAX - 1;
    s_nav[s_nav_n++] = (nav_t){ kind, param, 0, 0 };
    s_sel = s_top = 0;
    if (browse_needs_lib(kind)) {
        library_request();
        s_seen_lib_state = library_state();
    }
    if (library_ready() || !browse_needs_lib(kind)) browse_load();
    go(SCR_BROWSE);
}

static void browse_pop(void)
{
    if (s_nav_n && nav()->kind == B_PLAYLIST) playlist_browse_close();
    if (s_nav_n > 1) {
        s_nav_n--;
        s_sel = nav()->sel;
        s_top = nav()->top;
        browse_load();
        go(SCR_BROWSE);
    } else {
        s_nav_n = 0;
        s_sel = s_main_sel;
        s_top = s_main_top;
        go(SCR_MENU_MAIN);
    }
}

static const char *browse_title(void)
{
    if (!s_nav_n) return "";
    switch (nav()->kind) {
    case B_MUSIC:    return "Music";
    case B_ARTISTS:  return "Artists";
    case B_ALBUMS:   return "Albums";
    case B_ARTIST:   return s_cur_artist.name;
    case B_ALBUM:    return s_cur_album.name;
    case B_PLAYLIST: return nav()->param < s_nlists ? s_lists[nav()->param].name : "";
    }
    return "";
}

static int browse_header(void)
{
    browse_t k = nav()->kind;
    return (k == B_ARTIST || k == B_ALBUM || k == B_PLAYLIST) ? HDR_ROWS : 0;
}

static int browse_count(void)
{
    switch (nav()->kind) {
    case B_MUSIC:    return (int)library_track_count();
    case B_ARTISTS:  return (int)library_artist_count();
    case B_ALBUMS:   return (int)library_album_count();
    case B_ARTIST:   return HDR_ROWS + s_cur_artist.n_albums;
    case B_ALBUM:    return HDR_ROWS + (int)s_cur_album.n_tracks;
    case B_PLAYLIST: return HDR_ROWS + (int)playlist_browse_count();
    }
    return 0;
}

static void title_of_track(uint32_t t, char *buf, int len, bool with_no)
{
    static lib_track_t tr;
    if (!library_track(t, &tr)) { snprintf(buf, len, "?"); return; }
    if (with_no && tr.trackno) snprintf(buf, len, "%u. %s", tr.trackno, tr.title);
    else snprintf(buf, len, "%s", tr.title);
}

static void browse_row(int idx, char *buf, int len)
{
    nav_t *n = nav();
    int hdr = browse_header();
    if (idx < hdr) { snprintf(buf, len, "%s", idx == 0 ? "Shuffle" : "Play"); return; }
    int k = idx - hdr;
    uint32_t v;
    switch (n->kind) {
    case B_MUSIC:
        if (library_song_az((uint32_t)k, &v)) title_of_track(v, buf, len, false);
        else snprintf(buf, len, "?");
        break;
    case B_ARTISTS: {
        lib_artist_t a;
        snprintf(buf, len, "%s", library_artist((uint32_t)k, &a) ? a.name : "?");
        break;
    }
    case B_ALBUMS: {
        lib_album_t a;
        if (library_album_az((uint32_t)k, &v) && library_album(v, &a))
            snprintf(buf, len, "%s", a.name);
        else snprintf(buf, len, "?");
        break;
    }
    case B_ARTIST: {
        lib_album_t a;
        snprintf(buf, len, "%s",
                 library_album(s_cur_artist.first_album + (uint32_t)k, &a) ? a.name : "?");
        break;
    }
    case B_ALBUM:
        title_of_track(s_cur_album.first_track + (uint32_t)k, buf, len, true);
        break;
    case B_PLAYLIST: {
        char path[PL_PATH_MAX];
        if (!playlist_browse_entry((uint32_t)k, path, sizeof path)) { snprintf(buf, len, "?"); break; }
        if (library_title_for_path(path, buf, (uint32_t)len)) break;
        const char *b = strrchr(path, '/');
        b = b ? b + 1 : path;
        snprintf(buf, len, "%s", b);
        char *dot = strrchr(buf, '.');
        if (dot && dot != buf) *dot = '\0';
        break;
    }
    }
}

static void draw_library_wait(void)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    char l[40];
    lib_state_t st = library_state();
    if (st == LIB_FAILED) {
        center_text(&font_ui14, 70, settings_mounted() ? "No music found" : "No SD card", GFX_BLACK);
        center_text(&font_ui11, 100, "Add music, then try again", GFX_DARK);
    } else if (st == LIB_BUILDING) {
        center_text(&font_ui14, 56, "Building library", GFX_BLACK);
        snprintf(l, sizeof l, "%u %%", library_progress());
        center_text(&font_ui18b, 84, l, GFX_BLACK);
        gfx_progress_bar(30, 116, 140, 10, library_progress(), 100);
        center_text(&font_ui11, 140, "Only needed after music", GFX_DARK);
        center_text(&font_ui11, 156, "changes. Playback continues.", GFX_DARK);
    } else {
        center_text(&font_ui14, 70, "Scanning music...", GFX_BLACK);
    }
}

static void draw_browse(void)
{
    if (browse_needs_lib(nav()->kind) && !library_ready()) {
        draw_library_wait();
        return;
    }
    draw_list(browse_row, browse_count(), browse_header());
}

static void browse_activate(void)
{
    nav_t *n = nav();
    if (browse_needs_lib(n->kind) && !library_ready()) {
        if (library_state() == LIB_FAILED) { library_request(); s_dirty = true; }
        return;
    }
    int hdr = browse_header();
    int k = s_sel - hdr;
    uint32_t v;
    switch (n->kind) {
    case B_MUSIC:    play_songs_az((uint32_t)s_sel); break;
    case B_ARTISTS:  browse_push(B_ARTIST, (uint16_t)s_sel); break;
    case B_ALBUMS:
        if (library_album_az((uint32_t)s_sel, &v)) browse_push(B_ALBUM, (uint16_t)v);
        break;
    case B_ARTIST:
        if (s_sel < hdr) play_range(s_cur_artist.first_track, s_cur_artist.n_tracks, 0, s_sel == 0);
        else browse_push(B_ALBUM, (uint16_t)(s_cur_artist.first_album + k));
        break;
    case B_ALBUM:
        if (s_sel < hdr) play_range(s_cur_album.first_track, s_cur_album.n_tracks, 0, s_sel == 0);
        else play_range(s_cur_album.first_track, s_cur_album.n_tracks, (uint32_t)k, false);
        break;
    case B_PLAYLIST: {
        const char *file = n->param < s_nlists ? s_lists[n->param].file : "";
        if (s_sel < hdr) start_play(file, 0, s_sel == 0);
        else start_play(file, (uint32_t)k, false);
        break;
    }
    }
}

/* ---- settings menu ------------------------------------------------------------------------------ */

enum { SET_CONTRAST, SET_ANIM, SET_REFRESH, SET_DARK, SET_TEXT, SET_EQ, SET_GAPLESS,
       SET_REPEAT, SET_USB, SET_ART, SET_SLEEP, SET_CHARGE, SET_NO_NTC, SET_CHARGER, SET_FUEL,
       SET_LIBRARY, SET_FIRMWARE, SET_COUNT };

static const uint16_t k_charge_opts[SETTINGS_CHARGE_COUNT] = SETTINGS_CHARGE_OPTS;
static const char *const k_text_sizes[3] = { "Small", "Medium", "Large" };

static void settings_row(int idx, char *buf, int len)
{
    settings_t *c = settings_get();
    switch (idx) {
    case SET_CONTRAST: snprintf(buf, len, "Contrast: %u", c->contrast); break;
    case SET_ANIM:     snprintf(buf, len, "Anim speed: %s",
                        (const char *[]){"clean","normal","fast"}[c->anim_speed]); break;
    case SET_REFRESH:  snprintf(buf, len, "Menu refresh: %s",
                        c->menu_refresh ? "classic" : "gentle"); break;
    case SET_DARK:     snprintf(buf, len, "Dark mode: %s", c->dark_mode ? "on":"off"); break;
    case SET_TEXT:     snprintf(buf, len, "Text size: %s", k_text_sizes[c->text_size]); break;
    case SET_EQ:       snprintf(buf, len, "EQ: %s", eq_preset_name(c->eq_preset)); break;
    case SET_GAPLESS:  snprintf(buf, len, "Gapless: %s", c->gapless ? "on":"off"); break;
    case SET_REPEAT:   snprintf(buf, len, "Repeat: %s",
                        (const char *[]){"off","all","one"}[c->repeat]); break;
    case SET_USB:      snprintf(buf, len, "USB: %s",
                        (const char *[]){"ask","storage","DAC","charge"}[c->usb_default]); break;
    case SET_ART:      snprintf(buf, len, "Album art: %s", c->album_art ? "on":"off"); break;
    case SET_SLEEP:    snprintf(buf, len, "Sleep after: %s",
                        power_timeout_label(c->sleep_timeout)); break;
    case SET_CHARGE:   snprintf(buf, len, "Charge rate: %u mA%s", c->charge_ma,
                        c->charge_ma == BATT_CHARGE_MA_DEFAULT ? " (BJ1)" : ""); break;
    case SET_NO_NTC:   snprintf(buf, len, "Force charge: %s", c->no_thermistor ? "on" : "off"); break;
    case SET_CHARGER:  snprintf(buf, len, "Charger: %s", npm1300_charger_state()); break;
    case SET_FUEL:     snprintf(buf, len, "Battery %%: %s", c->fuel_gauge ? "on" : "off"); break;
    case SET_LIBRARY:  snprintf(buf, len, "Rebuild library"); break;
    case SET_FIRMWARE: snprintf(buf, len, "Firmware: %s", fwu_running_version()); break;
    }
}

static void fw_screen_open(void)
{
    s_fw_nfiles  = settings_mounted() ? fwu_list(s_fw_files, FWU_MAX_FILES) : 0;
    s_fw_prev_ok = fwu_previous(s_fw_prev, sizeof s_fw_prev);
    s_sel = s_top = 0;
    go(SCR_FIRMWARE);
}

static void settings_activate(void)
{
    settings_t *c = settings_get();
    switch (s_sel) {
    case SET_CONTRAST:
    case SET_ANIM:
        s_adj_item = s_sel;
        s_scr = SCR_SETTING_ADJUST;
        break;
    case SET_DARK:
        c->dark_mode = !c->dark_mode;
        gfx_set_invert(c->dark_mode);
        s_want_full = true;
        break;
    case SET_TEXT:
        c->text_size = (uint8_t)((c->text_size + 1) % 3);
        s_top = 0;
        s_want_full = true;                     /* whole layout changes   */
        break;
    case SET_EQ:
        s_eq_band = 0;
        go(SCR_EQ);
        return;
    case SET_REFRESH: c->menu_refresh = !c->menu_refresh;         break;
    case SET_GAPLESS: c->gapless = !c->gapless;                   break;
    case SET_REPEAT:  c->repeat = (uint8_t)((c->repeat + 1) % 3); break;
    case SET_USB:     c->usb_default = (uint8_t)((c->usb_default + 1) % 4); break;
    case SET_ART:     c->album_art = !c->album_art;               break;
    case SET_SLEEP:
        c->sleep_timeout = (uint8_t)((c->sleep_timeout + 1) % POWER_TIMEOUT_COUNT);
        break;
    case SET_CHARGE: {
        unsigned i = 0;
        while (i < SETTINGS_CHARGE_COUNT && k_charge_opts[i] <= c->charge_ma) i++;
        if (i >= SETTINGS_CHARGE_COUNT ||
            (c->no_thermistor && k_charge_opts[i] > BATT_CHARGE_MA_NO_NTC_MAX))
            i = 0;                  /* no-NTC: options stop at 350 mA    */
        c->charge_ma = k_charge_opts[i];
        npm1300_set_charge_current(c->charge_ma);
        break;
    }
    case SET_NO_NTC:
        c->no_thermistor = !c->no_thermistor;
        if (c->no_thermistor && c->charge_ma > BATT_CHARGE_MA_NO_NTC_MAX)
            c->charge_ma = BATT_CHARGE_MA_NO_NTC_MAX;
        npm1300_set_no_ntc(c->no_thermistor);
        npm1300_set_charge_current(c->charge_ma);
        s_batt_last_poll = HAL_GetTick() - 10000u;   /* re-read charging */
        break;
    case SET_CHARGER:               /* read-only: just refresh the row   */
        break;
    case SET_FUEL:
        c->fuel_gauge = !c->fuel_gauge;
        fuelgauge_enable(c->fuel_gauge, c->batt_mah);
        s_batt_last_poll = HAL_GetTick() - 10000u;   /* redraw the icon   */
        s_batt_last_draw = 0;
        break;
    case SET_LIBRARY:
        if (!settings_mounted()) { ui_toast("No SD card"); return; }
        library_rebuild();
        ui_toast("Rebuilding library");
        return;
    case SET_FIRMWARE:
        fw_screen_open();
        return;
    }
    settings_save();
    s_dirty = true;
}

/* ---- adjust ------------------------------------------------------------------------------------- */

static void draw_adjust(void)
{
    settings_t *c = settings_get();
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    const char *name = (s_adj_item == SET_CONTRAST) ? "Contrast" : "Anim speed";
    int val  = (s_adj_item == SET_CONTRAST) ? c->contrast : c->anim_speed;
    int maxv = (s_adj_item == SET_CONTRAST) ? 4 : 2;
    gfx_text(&font_ui18b, 20, 60, name, GFX_BLACK);
    gfx_progress_bar(20, 100, 160, 16, (uint32_t)val, (uint32_t)maxv);
    gfx_text(&font_ui11, 20, 130, "vol +/- to adjust, back to exit", GFX_DARK);
}

static void adjust_delta(int d)
{
    settings_t *c = settings_get();
    if (s_adj_item == SET_CONTRAST) {
        int v = c->contrast + d;
        if (v < 0) v = 0;
        if (v > 4) v = 4;
        c->contrast = (uint8_t)v;
        eink_set_contrast(c->contrast);
    } else {
        int v = c->anim_speed + d;
        if (v < 0) v = 0;
        if (v > 2) v = 2;
        c->anim_speed = (uint8_t)v;
    }
    settings_save();
    s_dirty = true;
    s_want_full = s_want_real_full = (s_adj_item == SET_CONTRAST);
}

static void back_to_settings(void) { go(SCR_MENU_SETTINGS); }

/* ---- EQ ------------------------------------------------------------------------------------------ */

#define EQ_Y0     104                /* 0 dB line                          */
#define EQ_PX_DB  4

static void draw_eq(void)
{
    settings_t *c = settings_get();
    const int8_t *g = settings_eq_gains();
    char l[40];
    gfx_clear(GFX_WHITE);
    draw_status_bar();

    snprintf(l, sizeof l, "Preset: %s", eq_preset_name(c->eq_preset));
    gfx_text(&font_ui11, 4, 23, l, GFX_BLACK);
    if (c->eq_preset != 0 && eq_active()) {
        int p = eq_preamp_tenths();
        snprintf(l, sizeof l, "pre %d.%d dB", p / 10, (p < 0 ? -p : p) % 10);
        gfx_text(&font_ui11, 196 - gfx_text_width(&font_ui11, l), 23, l, GFX_DARK);
    }
    uint16_t hz = eq_band_hz[s_eq_band];
    if (hz >= 1000) snprintf(l, sizeof l, "%u kHz  %+d dB", hz / 1000, g[s_eq_band]);
    else            snprintf(l, sizeof l, "%u Hz  %+d dB", hz, g[s_eq_band]);
    center_text(&font_ui11, 38, l, GFX_BLACK);

    gfx_hline(0, EQ_Y0, 200, GFX_LIGHT);
    static const char *const lab[EQ_BANDS] = {
        "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };
    for (int b = 0; b < EQ_BANDS; b++) {
        int x = b * 20;
        int h = g[b] * EQ_PX_DB;
        if (h > 0) gfx_fill_rect(x + 6, EQ_Y0 - h, 8, h, GFX_BLACK);
        if (h < 0) gfx_fill_rect(x + 6, EQ_Y0 + 1, 8, -h, GFX_BLACK);
        if (!h)    gfx_fill_rect(x + 6, EQ_Y0 - 1, 8, 3, GFX_BLACK);
        int lw = gfx_text_width(&font_ui11, lab[b]);
        gfx_text(&font_ui11, x + (20 - lw) / 2, 156, lab[b], GFX_BLACK);
        if (b == s_eq_band) {
            gfx_rect(x + 1, 52, 18, 104, GFX_BLACK);
            gfx_invert_rect(x + 1, 155, 18, 13);
        }
    }
    gfx_text(&font_ui11, 4, 182, eq_rate_limited() ? "Off for >96 kHz (bit-perfect)"
                                                   : "vol: gain  play: preset", GFX_DARK);
}

static void eq_edit(int d)
{
    settings_t *c = settings_get();
    if (c->eq_preset != EQ_PRESET_CUSTOM) {
        const int8_t *g = eq_preset_gains(c->eq_preset);
        for (int b = 0; b < EQ_BANDS; b++) c->eq_custom[b] = g ? g[b] : 0;
        c->eq_preset = EQ_PRESET_CUSTOM;
    }
    int v = c->eq_custom[s_eq_band] + d;
    if (v >  EQ_GAIN_MAX) v =  EQ_GAIN_MAX;
    if (v < -EQ_GAIN_MAX) v = -EQ_GAIN_MAX;
    c->eq_custom[s_eq_band] = (int8_t)v;
    c->eq_on = true;
    settings_apply_eq();
    settings_save();
    s_dirty = true;
}

static void eq_next_preset(void)
{
    settings_t *c = settings_get();
    c->eq_preset = (uint8_t)((c->eq_preset + 1) % EQ_PRESET_COUNT);
    c->eq_on = c->eq_preset != 0;
    settings_apply_eq();
    settings_save();
    s_dirty = true;
}

/* ---- firmware -------------------------------------------------------------------------------------- */

#define FW_ROWS_FIXED 2              /* running, previous                  */

static int fw_count(void)
{
    return FW_ROWS_FIXED + (s_fw_nfiles ? (int)s_fw_nfiles : 1);
}

static void fw_row(int idx, char *buf, int len)
{
    if (idx == 0) { snprintf(buf, len, "Running %s %s", fwu_running_version(), FW_CHANNEL); return; }
    if (idx == 1) {
        snprintf(buf, len, s_fw_prev_ok ? "Previous: %s" : "Previous: none", s_fw_prev);
        return;
    }
    if (!s_fw_nfiles) { snprintf(buf, len, "No .bin in /Firmware"); return; }
    const fwu_file_t *f = &s_fw_files[idx - FW_ROWS_FIXED];
    snprintf(buf, len, "Install %s", f->version[0] && f->version[0] != '?' ? f->version : f->name);
}

static void fw_activate(void)
{
    if (s_sel == 0) return;
    if (s_sel == 1) {
        if (!s_fw_prev_ok) { ui_toast("No previous firmware"); return; }
        s_fw_action = -1;
    } else {
        if (!s_fw_nfiles) { ui_toast("Copy a .bin to /Firmware"); return; }
        s_fw_action = s_sel - FW_ROWS_FIXED;
    }
    go(SCR_FW_CONFIRM);
}

static void draw_fw_confirm(void)
{
    char l[48];
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    if (s_fw_action < 0) {
        gfx_text(&font_ui14, 8, 30, "Switch to previous", GFX_BLACK);
        snprintf(l, sizeof l, "firmware (%s)?", s_fw_prev);
        gfx_text(&font_ui14, 8, 50, l, GFX_BLACK);
    } else {
        const fwu_file_t *f = &s_fw_files[s_fw_action];
        gfx_text(&font_ui14, 8, 30, "Install firmware", GFX_BLACK);
        snprintf(l, sizeof l, "%s?", f->version[0] != '?' ? f->version : "from file");
        gfx_text(&font_ui14, 8, 50, l, GFX_BLACK);
        gfx_text_ellipsis(&font_ui11, 8, 72, 186, f->name, GFX_DARK);
    }
    gfx_text(&font_ui11, 8, 98,  "play = go, back = cancel", GFX_BLACK);
    gfx_text(&font_ui11, 8, 126, "The current firmware is kept.", GFX_DARK);
    gfx_text(&font_ui11, 8, 142, "If the new one won't start,", GFX_DARK);
    gfx_text(&font_ui11, 8, 158, "it switches back by itself.", GFX_DARK);
}

static void fw_progress(int pct, const char *what)
{
    char l[32];
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    center_text(&font_ui14, 60, what, GFX_BLACK);
    snprintf(l, sizeof l, "%d %%", pct);
    center_text(&font_ui18b, 88, l, GFX_BLACK);
    gfx_progress_bar(30, 120, 140, 10, (uint32_t)pct, 100);
    center_text(&font_ui11, 146, "Don't remove the SD card", GFX_DARK);
    eink_refresh_partial();
}

static void fw_go(void)
{
    if (usb_app_busy()) { ui_toast("Unplug USB first"); return; }
    player_stop();
    settings_flush();
    const char *err = "?";
    if (s_fw_action < 0) {
        fw_progress(100, "Restarting");
        diag_note_reset(DIAG_RESET_SOFTWARE);
        fwu_switch_previous(&err);
    } else {
        diag_note_reset(DIAG_RESET_SOFTWARE);
        fwu_install(s_fw_files[s_fw_action].name, fw_progress, &err);
    }
    /* only reached on failure                                             */
    ui_toast(err);
    fw_screen_open();
}

/* ---- error / now playing ---------------------------------------------------------------------------- */

static void draw_error(void)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    gfx_text(&font_ui14, 10, 70, s_err_msg ? s_err_msg : "Error", GFX_BLACK);
    gfx_text(&font_ui11, 10, 100, "play = continue to menu", GFX_BLACK);
    gfx_text(&font_ui11, 10, 118, "reboot: hold vol- + vol+ 5 s", GFX_DARK);
}

static void fmt_time(char *buf, int len, uint32_t ms)
{
    snprintf(buf, len, "%lu:%02lu",
             (unsigned long)(ms / 60000u), (unsigned long)((ms / 1000u) % 60u));
}

/* Track length text and the bar width that leaves room for it.          */
static int np_len_text(char *buf, int len)
{
    uint32_t ms = player_len_ms();
    if (ms) fmt_time(buf, len, ms);
    else    snprintf(buf, len, "-:--");
    return gfx_text_width(&font_ui11, buf);
}

static int np_bar_w(void)
{
    char t[16];
    return 196 - np_len_text(t, sizeof t) - 5 - TR_BAR_X;
}

static void draw_transport(void)
{
    uint32_t pos = player_pos_ms(), len = player_len_ms();
    char tbuf[16];
    int tw = np_len_text(tbuf, sizeof tbuf);
    gfx_fill_rect(0, TR_Y, 200, 200 - TR_Y, GFX_WHITE);
    gfx_progress_bar(TR_BAR_X, TR_BAR_Y, np_bar_w(), TR_BAR_H, pos, len ? len : 1);
    gfx_text(&font_ui11, 196 - tw, TR_BAR_Y + (TR_BAR_H - font_ui11.height) / 2,
             tbuf, GFX_BLACK);
}

/* Title under the art: bottom-aligned one gap above the bar, wrapped onto
 * a second line at a space when it doesn't fit and two lines still clear
 * the art by the gap (small text: exactly). Otherwise one line with "..". */
static void draw_np_title(const font_t *f, const char *s)
{
    const int maxw = 192;
    int h = f->height;
    if (gfx_text_width(f, s) > maxw && NP_TEXT_BOT - 2 * h >= NP_TEXT_TOP) {
        char l1[64];
        int n = 0, w = 0, brk = -1;
        for (; s[n] && n < (int)sizeof l1 - 1; n++) {
            char tmp[2] = { s[n], 0 };
            int a = gfx_text_width(f, tmp);
            if (w + a > maxw) break;
            if (s[n] == ' ') brk = n;
            w += a;
            l1[n] = s[n];
        }
        if (brk <= 0) brk = n;                  /* no space: hard break    */
        l1[brk] = '\0';
        const char *rest = s + brk;
        while (*rest == ' ') rest++;
        center_text(f, NP_TEXT_BOT - 2 * h, l1, GFX_BLACK);
        center_text(f, NP_TEXT_BOT - h, rest, GFX_BLACK);
    } else {
        int y = NP_TEXT_BOT - h;
        if (y < NP_TEXT_TOP) y = NP_TEXT_TOP;
        center_text(f, y, s, GFX_BLACK);
    }
}

static void draw_now_playing(void)
{
    const track_tags_t *t = player_tags();
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    const font_t *f = list_font();
    const uint8_t *art = player_art();
    if (art && settings_get()->album_art) {
        gfx_rect(ART_X - 1, ART_Y - 1, ART_SIZE + 2, ART_SIZE + 2, GFX_LIGHT);
        gfx_blit_gray_dither(ART_X, ART_Y, ART_SIZE, ART_SIZE, art);
        draw_np_title(f, t->title);
    } else {
        gfx_text_ellipsis(&font_ui18b, 6, 60, 188, t->title, GFX_BLACK);
        gfx_text_ellipsis(f, 6, 104, 188, t->album, GFX_DARK);
    }
    draw_transport();
    s_np_last_fill = gfx_progress_fill_px(np_bar_w(), player_pos_ms(),
                                          player_len_ms() ? player_len_ms() : 1);
}

/* ---- usb ------------------------------------------------------------------------------------------------ */

static const char *k_usb_items[] = { "USB storage", "USB DAC", "Charge only" };

static void draw_usb_prompt(void)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    gfx_text(&font_ui14, 16, 36, "Use this cable for:", GFX_BLACK);
    for (int i = 0; i < 3; i++) {
        int y = 70 + i * 30;
        gfx_text(&font_ui14, 24, y + 6, k_usb_items[i], GFX_BLACK);
        if (i == s_usb_sel) gfx_invert_rect(12, y, 176, 30);
    }
}

static void draw_usb_active(void)
{
    gfx_clear(GFX_WHITE);
    draw_status_bar();
    bool msc = usb_app_storage_owned();
    gfx_text(&font_ui18b, 10, 40, msc ? "USB storage" : "USB DAC", GFX_BLACK);
    if (msc) {
        gfx_text(&font_ui11, 10, 80,  "The computer has the SD card.", GFX_BLACK);
        gfx_text(&font_ui11, 10, 98,  "Eject it there, or unplug the", GFX_BLACK);
        gfx_text(&font_ui11, 10, 114, "cable, to return to the player.", GFX_BLACK);
    } else {
        char l[40];
        uint32_t r = pipe_out_rate();
        gfx_text(&font_ui11, 10, 80,  "Playing audio from the computer.", GFX_BLACK);
        gfx_text(&font_ui11, 10, 98,  "vol +/- set the output level.", GFX_BLACK);
        gfx_text(&font_ui11, 10, 114, "Unplug to return to the player.", GFX_BLACK);
        if (r) {
            snprintf(l, sizeof l, "%lu.%lu kHz%s", (unsigned long)(r / 1000),
                     (unsigned long)((r % 1000) / 100), pipe_bit_perfect() ? ", bit-perfect" : "");
            gfx_text(&font_ui11, 10, 140, l, GFX_DARK);
        }
    }
}

void ui_show_usb_prompt(void)
{
    settings_t *c = settings_get();
    if (c->usb_default != 0) {
        s_usb_choice = (ui_usb_choice_t)c->usb_default;
        return;
    }
    s_usb_choice = UI_USB_ASK;
    s_usb_sel = 0;
    if (s_scr != SCR_USB_PROMPT && s_scr != SCR_USB_ACTIVE) s_return_scr = s_scr;
    go(SCR_USB_PROMPT);
}

void ui_close_usb_prompt(void)
{
    if (s_scr == SCR_USB_PROMPT) go(s_return_scr);
    s_usb_choice = UI_USB_ASK;
}

ui_usb_choice_t ui_usb_choice(void) { return s_usb_choice; }

void ui_usb_mode_changed(void)
{
    if (usb_app_busy()) {
        if (s_scr != SCR_USB_PROMPT && s_scr != SCR_USB_ACTIVE) s_return_scr = s_scr;
        go(SCR_USB_ACTIVE);
        return;
    }
    if (s_scr == SCR_USB_PROMPT || s_scr == SCR_USB_ACTIVE) {
        screen_t r = s_return_scr;
        if (r == SCR_NOW_PLAYING && player_state() == PLAYER_STOPPED) r = SCR_MENU_MAIN;
        if (r == SCR_USB_PROMPT || r == SCR_USB_ACTIVE || r == SCR_BROWSE) r = SCR_MENU_MAIN;
        if (r == SCR_MENU_MAIN) s_nav_n = 0;
        go(r);
    }
}

/* ---- input dispatch -------------------------------------------------------------------------------------- */

static bool is(const btn_event_t *ev, btn_id_t id, btn_event_type_t t)
{
    return ev->id == id && ev->type == t;
}

static bool short_or_repeat(const btn_event_t *ev, btn_id_t id)
{
    return ev->id == id && (ev->type == BTN_EV_SHORT || ev->type == BTN_EV_REPEAT);
}

static void menu_nav(int d)
{
    s_sel += d;
    if (s_sel < 0) s_sel = 0;
    s_dirty = true;
}

static bool is_back(const btn_event_t *ev)
{
    return is(ev, BTN_SW1, BTN_EV_DOUBLE) || is(ev, BTN_SW3, BTN_EV_LONG);
}

static void volume_key(int8_t d)
{
    player_volume_delta(d);
    s_vol_shown = true;
    s_status_tick = true;               /* status-bar partial only        */
}

void ui_handle_button(const btn_event_t *ev)
{
    s_btn_last = HAL_GetTick();         /* volume indicator timeout       */
    bool vol_ok = s_scr != SCR_SETTING_ADJUST && s_scr != SCR_EQ &&
                  !(s_scr == SCR_USB_ACTIVE && usb_app_storage_owned());
    if (vol_ok) {
        if (short_or_repeat(ev, BTN_SW4)) { volume_key(-2); return; }
        if (short_or_repeat(ev, BTN_SW5)) { volume_key(+2); return; }
    }

    if (is(ev, BTN_SW1, BTN_EV_LONG)) {
        if (s_scr == SCR_USB_PROMPT || s_scr == SCR_USB_ACTIVE ||
            s_scr == SCR_FW_CONFIRM) return;
        screen_t from = s_scr;
        if (player_resume_last()) {
            s_seen_player_seq = player_seq();
            s_seen_track_seq  = player_track_seq();
            s_np_return = (from == SCR_NOW_PLAYING) ? s_np_return : from;
            go(SCR_NOW_PLAYING);
        } else {
            play_failed_toast();
        }
        return;
    }

    switch (s_scr) {
    case SCR_MENU_MAIN:
        if (short_or_repeat(ev, BTN_SW2)) menu_nav(+1);
        if (short_or_repeat(ev, BTN_SW3)) menu_nav(-1);
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) main_activate();
        if (is(ev, BTN_SW1, BTN_EV_DOUBLE) && player_state() != PLAYER_STOPPED) {
            s_np_return = SCR_MENU_MAIN;
            go(SCR_NOW_PLAYING);
        }
        break;

    case SCR_BROWSE:
        if (short_or_repeat(ev, BTN_SW2)) menu_nav(+1);
        if (short_or_repeat(ev, BTN_SW3)) menu_nav(-1);
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) browse_activate();
        if (is_back(ev)) browse_pop();
        break;

    case SCR_MENU_SETTINGS:
        if (short_or_repeat(ev, BTN_SW2)) menu_nav(+1);
        if (short_or_repeat(ev, BTN_SW3)) menu_nav(-1);
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) settings_activate();
        if (is_back(ev)) {
            s_sel = s_top = 0;
            s_nav_n = 0;
            go(SCR_MENU_MAIN);
        }
        break;

    case SCR_SETTING_ADJUST:
        if (short_or_repeat(ev, BTN_SW4)) adjust_delta(-1);
        if (short_or_repeat(ev, BTN_SW5)) adjust_delta(+1);
        if (is(ev, BTN_SW1, BTN_EV_SHORT) || is(ev, BTN_SW3, BTN_EV_SHORT) || is_back(ev))
            back_to_settings();
        break;

    case SCR_EQ:
        if (short_or_repeat(ev, BTN_SW4)) eq_edit(-1);
        if (short_or_repeat(ev, BTN_SW5)) eq_edit(+1);
        if (short_or_repeat(ev, BTN_SW2) && s_eq_band < EQ_BANDS - 1) { s_eq_band++; s_dirty = true; }
        if (is(ev, BTN_SW3, BTN_EV_SHORT) && s_eq_band > 0) { s_eq_band--; s_dirty = true; }
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) eq_next_preset();
        if (is_back(ev)) { s_sel = SET_EQ; back_to_settings(); }
        break;

    case SCR_FIRMWARE:
        if (short_or_repeat(ev, BTN_SW2)) menu_nav(+1);
        if (short_or_repeat(ev, BTN_SW3)) menu_nav(-1);
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) fw_activate();
        if (is_back(ev)) { s_sel = SET_FIRMWARE; back_to_settings(); }
        break;

    case SCR_FW_CONFIRM:
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) fw_go();
        if (is(ev, BTN_SW3, BTN_EV_SHORT) || is_back(ev)) fw_screen_open();
        break;

    case SCR_NOW_PLAYING:
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) player_toggle_pause();
        if (is_back(ev)) {
            if (s_np_return == SCR_BROWSE && s_nav_n) { browse_load(); go(SCR_BROWSE); }
            else { s_nav_n = 0; go(SCR_MENU_MAIN); }
        }
        if (is(ev, BTN_SW2, BTN_EV_SHORT)) player_next();
        if (is(ev, BTN_SW3, BTN_EV_SHORT)) player_prev();
        break;

    case SCR_USB_PROMPT:
        if (is(ev, BTN_SW2, BTN_EV_SHORT)) { s_usb_sel = (s_usb_sel + 1) % 3; s_dirty = true; }
        if (is(ev, BTN_SW3, BTN_EV_SHORT)) { s_usb_sel = (s_usb_sel + 2) % 3; s_dirty = true; }
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) s_usb_choice = (ui_usb_choice_t)(s_usb_sel + 1);
        break;

    case SCR_USB_ACTIVE:
        break;

    case SCR_ERROR:
        if (is(ev, BTN_SW1, BTN_EV_SHORT)) go(SCR_MENU_MAIN);
        break;
    }
}

/* ---- lifecycle ---------------------------------------------------------------------------------------- */

void ui_splash(void)
{
    gfx_clear(GFX_WHITE);
    gfx_text(&font_ui18b, 55, 75, "e.player", GFX_BLACK);
    char l[32];
    snprintf(l, sizeof l, "v%s %s", FW_VERSION, FW_CHANNEL);
    center_text(&font_ui11, 100, l, GFX_BLACK);
    eink_refresh_full();
}

void ui_init(bool codec_ok, bool sd_ok)
{
    s_nlists = playlist_enumerate(s_lists, PL_MAX_LISTS);
    s_seen_mount_seq  = settings_mount_seq();
    s_seen_player_seq = player_seq();
    s_seen_track_seq  = player_track_seq();
    s_codec_ok = codec_ok;
    s_sel = s_top = 0;
    s_batt_last_poll = HAL_GetTick() - 10000u;
    if (!codec_ok || !sd_ok) {
        s_err_msg = !sd_ok ? "No SD card / bad card" : "Audio codec error";
        go(SCR_ERROR);
    } else {
        go(SCR_MENU_MAIN);
    }
}

void ui_prepare_sleep(void)
{
    bool inv = gfx_invert();
    gfx_set_invert(false);
    gfx_clear(GFX_WHITE);
    gfx_set_invert(inv);
    eink_refresh_full();
    s_partials_since_full = 0;
}

void ui_after_wake(void)
{
    if (s_scr == SCR_BROWSE && s_nav_n && nav()->kind == B_PLAYLIST)
        browse_load();                       /* its file handle died       */
    s_dirty = true;
    s_want_full = false;
    s_force_partial = true;
    s_np_last_fill = -1;
    s_batt_last_poll = HAL_GetTick() - 10000u;
    ui_poll();
}

static bool partial_budget_spent(void)
{
    return s_partials_since_full >= k_partial_budget[settings_get()->anim_speed];
}

/* 2.6.3: the hot-weather (fast) full waveform under-drives a cold panel,
 * so it is only used when the board is warm. The nPM1300 die sits a few
 * degrees above ambient at playback loads; charging heats it by up to
 * ~15 C, hence the higher threshold then. A failed read = normal full.   */
#define FAST_FULL_MIN_C      15
#define FAST_FULL_MIN_CHG_C  30
static bool fast_full_ok(void)
{
    static uint32_t t_read;
    static int16_t  deg = -100;
    uint32_t now = HAL_GetTick();
    if (deg == -100 || now - t_read >= 60000u) {
        int16_t d;
        deg = npm1300_die_temp_c(&d) ? d : -99;
        t_read = now;
    }
    return deg >= (npm1300_charging() ? FAST_FULL_MIN_CHG_C : FAST_FULL_MIN_C);
}

/* 2.6.3 refresh policy.
 *   Now Playing (album art; music is playing anyway): normal full refresh
 *     on entry, track change and when the partial budget is spent.
 *   Menus, "gentle" (default): a screen change is a partial plus a
 *     reinforcing pass (no flash, ~0.4 s slower); when the budget runs
 *     out, a fast full (short, fewer flashes) if warm, else a normal one.
 *     The reinforcing pass counts as two partials towards the budget.
 *   Menus, "classic": 2.6.1 behaviour - full refresh on every change of
 *     screen.                                                            */
static void do_refresh(void)
{
    bool spent = partial_budget_spent();
    if (s_force_partial || !(s_want_full || spent)) {
        eink_refresh_partial();
        s_partials_since_full++;
    } else if (s_scr == SCR_NOW_PLAYING || settings_get()->menu_refresh) {
        eink_refresh_full();
        s_partials_since_full = 0;
    } else if (spent || s_want_real_full) {
        if (fast_full_ok()) eink_refresh_full_fast();
        else                eink_refresh_full();
        s_partials_since_full = 0;
    } else {
        eink_refresh_partial_clean();
        s_partials_since_full += 2;
    }
    s_want_full = s_want_real_full = s_force_partial = false;
}

static void poll_changes(void)
{
    if (player_seq() != s_seen_player_seq) {
        bool track = player_track_seq() != s_seen_track_seq;
        s_seen_player_seq = player_seq();
        s_seen_track_seq  = player_track_seq();
        player_err_t e = player_take_error();
        if (e == PLAYER_ERR_OUTPUT)   ui_toast("Audio output error");
        if (e == PLAYER_ERR_NO_MUSIC) ui_toast("No playable music");
        if (s_scr == SCR_NOW_PLAYING) {
            if (player_state() == PLAYER_STOPPED) {
                if (s_np_return == SCR_BROWSE && s_nav_n) { browse_load(); go(SCR_BROWSE); }
                else { s_sel = s_top = 0; s_nav_n = 0; go(SCR_MENU_MAIN); }
            } else if (track) {
                s_np_last_fill = -1;
                go(SCR_NOW_PLAYING);
            } else {
                s_status_tick = true;
            }
        } else {
            s_status_tick = true;
        }
    }

    if (settings_mount_seq() != s_seen_mount_seq) {
        s_seen_mount_seq = settings_mount_seq();
        s_nlists = playlist_enumerate(s_lists, PL_MAX_LISTS);
        if (s_scr == SCR_BROWSE || s_scr == SCR_FIRMWARE || s_scr == SCR_FW_CONFIRM) {
            playlist_browse_close();
            s_nav_n = 0;
            s_sel = s_top = 0;
            s_scr = SCR_MENU_MAIN;
        }
        if (s_scr == SCR_MENU_MAIN && s_sel >= main_count()) s_sel = main_count() - 1;
        if (s_scr == SCR_ERROR && s_codec_ok) { s_sel = s_top = 0; s_scr = SCR_MENU_MAIN; }
        s_dirty = s_want_full = true;
    }

    /* library progress / completion while a library list is waiting     */
    if (s_scr == SCR_BROWSE && s_nav_n && browse_needs_lib(nav()->kind)) {
        lib_state_t st = library_state();
        uint8_t pct = library_progress();
        uint32_t now = HAL_GetTick();
        if (st != s_seen_lib_state) {
            s_seen_lib_state = st;
            if (st == LIB_READY) browse_load();
            s_dirty = true;
        } else if (st == LIB_BUILDING && pct != s_seen_lib_pct && now - s_lib_draw_t >= 3000) {
            s_seen_lib_pct = pct;
            s_lib_draw_t = now;
            s_dirty = true;
        }
    }

    switch (fwu_poll()) {
    case FWU_EVT_INSTALLED: {
        static char m[32];
        snprintf(m, sizeof m, "Firmware %s installed", fwu_running_version());
        ui_toast(m);
        break;
    }
    case FWU_EVT_ROLLED_BACK: ui_toast("Update failed: rolled back"); break;
    default: break;
    }

    if (s_toast[0] && !toast_active()) {
        s_toast[0] = '\0';
        s_status_tick = true;
    }
    if (s_vol_shown && HAL_GetTick() - s_btn_last >= VOL_SHOW_MS) {
        s_vol_shown = false;
        s_status_tick = true;
    }
}

static void poll_battery(uint32_t now)
{
    if (now - s_batt_last_poll < 10000) return;
    s_batt_last_poll = now;

    bool absent = !npm1300_battery_present();
    if (absent != s_batt_absent) {
        if (++s_absent_votes >= 2 || s_batt_last_draw == 0) {
            s_batt_absent = absent;
            s_absent_votes = 0;
            s_batt_last_draw = now ? now : 1;
            s_batt_tick = true;
        } else {
            s_batt_last_poll = now - 8000u;
        }
    } else {
        s_absent_votes = 0;
    }
    if (s_batt_absent) return;

    int fg = fuelgauge_percent();                 /* -1 = gauge off/invalid */
    uint8_t pct = fg >= 0 ? (uint8_t)fg : npm1300_battery_percent();
    bool chg = npm1300_charging();
    bool crossed = gfx_battery_fill_px(pct) != gfx_battery_fill_px(s_batt_pct) ||
                   (fg >= 0 && fg != s_batt_shown_pct) || (fg < 0 && s_batt_shown_pct >= 0);
    if ((crossed && now - s_batt_last_draw >= 60000) || chg != s_batt_chg ||
        s_batt_last_draw == 0) {
        s_batt_pct = pct;
        s_batt_shown_pct = fg;
        s_batt_chg = chg;
        s_batt_last_draw = now ? now : 1;
        s_batt_tick = true;
    }
}

void ui_poll(void)
{
    uint32_t now = HAL_GetTick();

    eink_service();
    if (!eink_is_asleep() && now - s_last_refresh >= PANEL_IDLE_SLEEP_MS)
        eink_sleep();

    poll_changes();
    poll_battery(now);

    if (s_scr == SCR_NOW_PLAYING && player_state() == PLAYER_PLAYING) {
        uint32_t pos = player_pos_ms(), len = player_len_ms();
        int fill = gfx_progress_fill_px(np_bar_w(), pos, len ? len : 1);
        if (fill != s_np_last_fill && now - s_np_last_draw >= 2000) {
            s_np_last_draw = now;
            s_np_last_fill = fill;
            s_np_tick = true;
        }
    }

    if (!s_dirty && (s_batt_tick || s_np_tick || s_status_tick)) {
        if (partial_budget_spent()) {
            s_dirty = s_want_full = true;
        } else {
            diag_step(STEP_UI_DRAW);
            if (s_status_tick) {
                status_bar_now();
                s_batt_tick = false;
            }
            if (s_batt_tick) {
                /* width can change with the % text: redraw the whole bar */
                status_bar_now();
            }
            if (s_np_tick && s_scr == SCR_NOW_PLAYING) {
                draw_transport();
                eink_refresh_partial_area(0, TR_Y, 200, 200 - TR_Y);
                s_partials_since_full++;
            }
            s_batt_tick = s_np_tick = s_status_tick = false;
            s_last_refresh = HAL_GetTick();
            return;
        }
    }

    if (!s_dirty) return;
    s_dirty = false;
    s_batt_tick = s_np_tick = s_status_tick = false;

    diag_step(STEP_UI_DRAW);
    switch (s_scr) {
    case SCR_MENU_MAIN:      draw_list(main_row, main_count(), 0);     break;
    case SCR_MENU_SETTINGS:  draw_list(settings_row, SET_COUNT, 0);    break;
    case SCR_SETTING_ADJUST: draw_adjust();                            break;
    case SCR_NOW_PLAYING:    draw_now_playing();                       break;
    case SCR_USB_PROMPT:     draw_usb_prompt();                        break;
    case SCR_USB_ACTIVE:     draw_usb_active();                        break;
    case SCR_BROWSE:         draw_browse();                            break;
    case SCR_EQ:             draw_eq();                                break;
    case SCR_FIRMWARE:       draw_list(fw_row, fw_count(), FW_ROWS_FIXED); break;
    case SCR_FW_CONFIRM:     draw_fw_confirm();                        break;
    case SCR_ERROR:          draw_error();                             break;
    }

    do_refresh();
    s_last_refresh = HAL_GetTick();
}
