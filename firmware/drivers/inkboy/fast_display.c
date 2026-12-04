#include "fast_display.h"
#include "drive_counters.h"
#include "gray_plan.h"
#include "gray_plan_parallel.h"
#include "diag.h"                     /* PORT: crash-log breadcrumbs */
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <inttypes.h>

/* InkBoy main/fast_display.c. PORT changes against upstream, each marked:
 *   - the drive counters are a static object instead of a heap block (the player's heap belongs
 *     to the audio decoders; a 25 KB block that never moves would fragment it);
 *   - fast_display_release();
 *   - player 2.9.0: the grayscale drive is back (it was removed in 2.7.0), from the display-test
 *     copy, which ran it on this board. Its 104 KB plan is not on the heap: it lives in a
 *     workspace lent by the caller (the library's build arena, idle outside library builds) via
 *     fast_display_set_gray_workspace(). History (120 KB) and the weak-W>L buffers stay off. The
 *     follow-up masks sit in SRAM4. */

/* PORT: static instead of heap_caps_calloc(). */
static drive_counters_t drive_counters_store;
static drive_counters_t *drive_counters;
static unsigned dither_black = DITHER_PULSES_DEFAULT, dither_white = DITHER_PULSES_DEFAULT;

esp_err_t fast_display_set_dither_pulses(unsigned black_pulses, unsigned white_pulses)
{
    if (!black_pulses || black_pulses > DITHER_PULSES_MAX || !white_pulses || white_pulses > DITHER_PULSES_MAX)
        return ESP_ERR_INVALID_ARG;
    dither_black = black_pulses; dither_white = white_pulses;
    return ESP_OK;
}

/* ---- grayscale (player 2.9.0) ------------------------------------------------------------------- */
static gray_plan_t *gray_plan;               /* PORT: in the lent workspace, NULL without one     */
static void *gray_workspace;
static gray_config_t gray_settings = GRAY_CONFIG_DEFAULT;
static const uint8_t *gray_game;
static game_view_t gray_view = GAME_VIEW_CLASSIC;
static unsigned gray_strength = GRAY_STRENGTH_DEFAULT, gray_applied_strength;
static bool gray_immediate = GRAY_IMMEDIATE_DEFAULT;
static unsigned gray_last_scans;
static unsigned gray_holds = GRAY_HOLDS_DEFAULT;
/* PORT: history and weak W>L off (no memory for them): plan->history stays NULL. */
static const gray_adaptive_t gray_adaptive = {0, 0, {-1, 0, 0, 0, 0, 0}, {150, 0, 0, 0, 0, 0}};
/* PORT: SRAM4 (16 KB, otherwise unused), retained in Stop 2. */
static uint8_t gray_follow_black[SSD1681_FRAME_BYTES] __attribute__((section(".sram4"), aligned(4)));
static uint8_t gray_follow_white[SSD1681_FRAME_BYTES] __attribute__((section(".sram4"), aligned(4)));

size_t fast_display_gray_workspace_bytes(void) { return sizeof(gray_plan_t); }

static ssd1681_handle_t owner;
static display_mode_t selected;

bool fast_display_set_gray_workspace(void *mem, size_t len)
{
    if (mem && len < sizeof(gray_plan_t)) return false;
    if (!mem && selected == DISPLAY_GRAYSCALE) owner = NULL;   /* PORT: the plan is gone */
    gray_workspace = mem;
    if (!mem) gray_plan = NULL;
    return true;
}
bool fast_display_gray_mode(void) { return owner && selected == DISPLAY_GRAYSCALE; }

void fast_display_set_gray_game_view(const uint8_t *packed, game_view_t view)
{
    gray_game = packed;
    gray_view = view;
    if (gray_plan) gray_plan->view = view;
}
esp_err_t fast_display_set_gray_strength(unsigned preset)
{
    if (preset > 3) return ESP_ERR_INVALID_ARG;
    gray_strength = preset;
    return ESP_OK;
}
unsigned fast_display_gray_last_scans(void) { return gray_last_scans; }

static DMA_ATTR uint8_t previous[SSD1681_FRAME_BYTES];
static DMA_ATTR uint8_t black[SSD1681_FRAME_BYTES], white[SSD1681_FRAME_BYTES];
static unsigned updates;
static bool prepared;
static int64_t last_start;
static bool hold_end_pending;

void fast_display_release(void) { owner = NULL; prepared = false; hold_end_pending = false; }

unsigned fast_display_pending(ssd1681_handle_t d)
{
    if (!d || d != owner) return 0;
    if (selected == DISPLAY_GRAYSCALE)
        return gray_plan ? (gray_plan->pending ? gray_plan->pending : hold_end_pending ? 1 : 0) : 0;
    if (!drive_counters) return 0;
    if (hold_end_pending && !drive_counters->pending_pixels)
        return 1; /* Physical HOLD ending still needs delivery. */
    return drive_counters->pending_pixels;
}

esp_err_t fast_display_full(ssd1681_handle_t d, const uint8_t *frame, display_mode_t mode)
{
    if (!d || !frame || mode >= DISPLAY_MODE_COUNT) return ESP_ERR_INVALID_ARG;
    owner = NULL; prepared = false;
    hold_end_pending = false;
    const bool gray = mode == DISPLAY_GRAYSCALE;
    if (gray && !gray_workspace) return ESP_ERR_NO_MEM;        /* PORT: no lent workspace */
    if (gray) {
        gray_plan = gray_workspace;                             /* PORT */
        memset(gray_plan, 0, sizeof *gray_plan);
        drive_counters = NULL;
    } else {
        gray_plan = NULL;
        drive_counters = &drive_counters_store;                 /* PORT */
    }
    ssd1681_timing_t timing;
    esp_err_t error = ssd1681_vendor_full(d, frame, SSD1681_FRAME_BYTES, &timing);
    if (!error) error = ssd1681_vendor_enable_mixed(d);
    if (!error) error = ssd1681_vendor_set_mixed_frames(d, 1);
    if (!error) error = ssd1681_vendor_set_fast_transport(d, true);
    if (!error && gray) error = ssd1681_vendor_gray_frame_rate(d, 7);
    if (!error && gray) error = ssd1681_vendor_gray_strength(d, gray_strength);
    if (error) return error;
    if (gray) {
        gray_applied_strength = gray_strength;
        gray_plan->config = gray_settings;
        gray_plan->view = gray_view;
        gray_plan->history = NULL;
        gray_plan->history_mode = 0;
        gray_plan->adaptive = gray_adaptive;
        gray_plan->adaptive_configured = true;
        gray_plan_parallel_seed(gray_plan, frame);
        gray_plan_parallel_target(gray_plan, frame, gray_game);
    } else {
        drive_counters_seed(drive_counters, frame);
    }
    memcpy(previous, frame, sizeof(previous));
    owner = d; selected = mode; updates = 0; last_start = 0;
    ESP_LOGI("fast_display", "PLAYER_DISPLAY_FULL,mode,%u,busy_us,%" PRId64, mode, timing.busy_us);
    return ESP_OK;
}

esp_err_t fast_display_finish(ssd1681_handle_t d, const uint8_t *frame)
{
    if (!d || !frame) return ESP_ERR_INVALID_ARG;
    owner = NULL; prepared = false;
    hold_end_pending = false;
    /* The final full refresh is reserved by the lifetime cap, so preparing another fast waveform
     * can be rejected here even though cleaning succeeded. */
    ssd1681_timing_t timing = {0};
    esp_err_t error = ssd1681_vendor_full(d, frame, SSD1681_FRAME_BYTES, &timing);
    ESP_LOGI("fast_display", "PLAYER_DISPLAY_FINISH,busy_us,%" PRId64 ",error,%d", timing.busy_us, error);
    return error;
}

static void wait_drive_period(void)
{
    unsigned period = fast_display_drive_period_us(selected);
    if (selected == DISPLAY_GRAYSCALE && gray_immediate) period = 30000;
    const int64_t remaining = last_start + period - esp_timer_get_time();
    if (last_start && remaining > 0) vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000));
}

/* InkBoy gray_update(), without the adaptive/weak-wave branches (off here) and the cost estimate
 * the game loop used for slot timing. */
static esp_err_t gray_update(ssd1681_handle_t d, const uint8_t *frame)
{
    gray_last_scans = 0;
    wait_drive_period();
    const int64_t start = esp_timer_get_time();
    bool immediate = gray_immediate;
    unsigned holds = gray_holds;
    diag_step(STEP_GRAY_PLAN);                                  /* PORT */
    unsigned driven = immediate ?
        gray_plan_parallel_prepare_pair(gray_plan, frame, gray_game, black, white,
                                        gray_follow_black, gray_follow_white, holds) :
        gray_plan_parallel_prepare(gray_plan, frame, gray_game, black, white);
    diag_step(STEP_GRAY_SCAN);                                  /* PORT */
    if (!gray_plan->pending && !hold_end_pending) return ESP_OK;
    ssd1681_timing_t timing = {0};
    esp_err_t error = ESP_OK;
    if (gray_applied_strength != gray_strength) {
        error = ssd1681_analog_power(d, false, &timing);
        if (!error) error = ssd1681_vendor_gray_strength(d, gray_strength);
        if (!error) gray_applied_strength = gray_strength;
    }
    if (!error && prepared) error = ssd1681_vendor_mixed_resume(d, &timing);
    if (!error) {
        ++gray_last_scans;
        error = ssd1681_vendor_mixed_scan(d, black, white, SSD1681_FRAME_BYTES, &timing);
    }
    if (error) { owner = NULL; return error; }
    unsigned follow_driven = 0;
    if (immediate && driven) {
        /* Do not log, sleep or walk the planner between drive and HOLD. */
        ssd1681_timing_t hold_timing = {0};
        ++gray_last_scans;
        error = ssd1681_vendor_mixed_scan(d, gray_follow_black, gray_follow_white,
                                          SSD1681_FRAME_BYTES, &hold_timing);
        for (unsigned i = 0; i < SSD1681_FRAME_BYTES; ++i)
            follow_driven += (unsigned)__builtin_popcount((unsigned)(gray_follow_black[i] | gray_follow_white[i]));
    }
    if (!error && follow_driven)
        gray_plan_parallel_complete_pair(gray_plan, black, white, gray_follow_black, gray_follow_white);
    else gray_plan_parallel_complete(gray_plan, black, white);
    /* A follow-up that still drove pixels needs a subsequent HOLD ending.
     * A zero-mask follow-up has already delivered that ending. */
    hold_end_pending = driven != 0 && (!immediate || error || follow_driven);
    updates += gray_last_scans;
    if (error) { owner = NULL; return error; }
    ESP_LOGI("fast_display", "PLAYER_GRAY_SCAN,start_us,%" PRId64 ",total_us,%" PRId64
             ",driven,%u,pending,%u,scans,%u", start, esp_timer_get_time() - start,
             driven, gray_plan->pending, gray_last_scans);
    prepared = true; last_start = start;
    return ESP_OK;
}

esp_err_t fast_display_update(ssd1681_handle_t d, const uint8_t *frame)
{
    if (!d || !frame) return ESP_ERR_INVALID_ARG;
    if (d != owner) return ESP_ERR_INVALID_STATE;
    if (selected == DISPLAY_GRAYSCALE) return gray_plan ? gray_update(d, frame) : ESP_ERR_INVALID_STATE;
    if (!hold_end_pending && !drive_counters->pending_pixels &&
        !memcmp(previous, frame, sizeof(previous))) return ESP_OK;
    const int64_t remaining = last_start + fast_display_drive_period_us(selected) - esp_timer_get_time();
    if (last_start && remaining > 0)
        vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000));
    const int64_t start = esp_timer_get_time();
    ssd1681_timing_t timing;
    esp_err_t error = ESP_OK;
    /* No-op if already powered; after idle, resuming does not reset RAM. */
    if (prepared) error = ssd1681_vendor_mixed_resume(d, &timing);
    /* Anchor cadence after an idle power startup, so its time cannot shorten
     * the interval between the resumed image and the following image. */
    const int64_t activation_start = esp_timer_get_time();
    const int64_t gap = last_start ? activation_start - last_start : 0;
    unsigned driven = drive_counters_prepare(drive_counters, frame, dither_black, dither_white, black, white);
    if (!error) error = ssd1681_vendor_mixed_scan(d, black, white, sizeof(previous), &timing);
    if (error) { owner = NULL; return error; }
    drive_counters_complete(drive_counters, black, white);
    /* Keep a successor pending until an all-HOLD mask is delivered.
     * Fresh target changes produce active masks and defer this ending. */
    hold_end_pending = driven != 0;
    memcpy(previous, frame, sizeof(previous));
    prepared = true; last_start = activation_start; ++updates;
    ESP_LOGI("fast_display", "PLAYER_DISPLAY_UPDATE,mode,%u,n,%u,driven,%u,gap_us,%" PRId64
             ",busy_us,%" PRId64 ",total_us,%" PRId64,
             selected, updates, driven, gap, timing.busy_us, esp_timer_get_time() - start);
    return ESP_OK;
}
