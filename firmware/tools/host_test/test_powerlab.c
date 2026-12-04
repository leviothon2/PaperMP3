/* Host test for app/powerlab.c (2.8.0-powerlab): feature mask, quarantine rules after a crash, the
 * flight recorder that survives a reset, the crash-log text, and the CSV / log writers.
 * A "reset" is simulated by calling pl_boot() again: the .noinit ring is a plain static here and
 * keeps its contents, exactly as RAM does across a reset that keeps the 1.8 V rail. */
#include "powerlab.h"
#include "settings.h"
#include "player.h"
#include "fuelgauge.h"
#include "usb_app.h"
#include "diag.h"
#include "npm1300.h"
#include "ff.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- stubs ---------------------------------------------------------------------- */
static uint32_t now_ms = 1000;
uint32_t HAL_GetTick(void) { return now_ms; }
volatile uint32_t g_diag_step;
static settings_t cfg;
settings_t *settings_get(void) { return &cfg; }
static bool mounted = true;
bool settings_mounted(void) { return mounted; }
player_state_t player_state(void) { return PLAYER_STOPPED; }
int fuelgauge_percent(void) { return 55; }
bool usb_app_storage_owned(void) { return false; }
bool npm1300_fg_sample(uint16_t *mv, int32_t *ma) { *mv = 3912; *ma = -123; return true; }
static diag_info_t info;
static bool abnormal;
const diag_info_t *diag_info(void) { return &info; }
bool diag_abnormal(void) { return abnormal; }

static char files[2][16384];
static size_t flen[2];
static int which(const char *p) { return strstr(p, "csv") ? 0 : 1; }
#define IDX(f) ((f)->idx & 1)
FRESULT f_open(FIL *f, const char *p, BYTE m) { f->idx = which(p); if (m & FA_CREATE_ALWAYS) flen[f->idx] = 0; return FR_OK; }
FRESULT f_write(FIL *f, const void *b, UINT n, UINT *bw)
{
    int i = IDX(f);
    if (n >= sizeof files[0] || flen[i] + n >= sizeof files[0]) return FR_DISK_ERR;
    memcpy(&files[i][flen[i]], b, n); flen[i] += n; files[i][flen[i]] = 0;
    *bw = n; return FR_OK;
}
FRESULT f_close(FIL *f) { (void)f; return FR_OK; }
FRESULT f_unlink(const char *p) { flen[which(p)] = 0; return FR_OK; }
uint32_t f_size(FIL *f) { return (uint32_t)flen[f->idx]; }

static void reset_to(diag_reset_t kind, diag_step_t step)
{
    memset(&info, 0, sizeof info);
    info.kind = kind; info.step = step;
    abnormal = kind == DIAG_RESET_FAULT || kind == DIAG_RESET_BROWNOUT || kind == DIAG_RESET_ERROR;
    pl_boot();
}

int main(void)
{
    cfg.lab_mask = PL_MASK_DEFAULT;
    cfg.pl_pause = 1; cfg.pl_progress = 2; cfg.pl_batt = 3; cfg.pl_tick = 1;

    /* 1. first power-on: nothing quarantined, defaults as documented */
    reset_to(DIAG_RESET_POWER_ON, STEP_NONE);
    CHECK(pl_quarantined() == 0, "fresh boot quarantined %04X", pl_quarantined());
    CHECK(pl_on(PL_LSLEEP) && pl_on(PL_CLK_CRUISE) && !pl_on(PL_PWM_LEAN), "default mask");
    CHECK(pl_pause_off_ms() == 5000 && pl_progress_ms() == 10000 && pl_batt_poll_ms() == 30000 &&
          pl_lsleep_tick_ms() == 1000, "default parameters");

    /* 2. the run dies inside Stop 2: light sleep is quarantined, the events before it are logged */
    pl_event(PLE_CLK_CRUISE, 0);
    now_ms += 10; pl_event(PLE_LS_ENTER, 1000);
    reset_to(DIAG_RESET_FAULT, STEP_PL_STOP2);
    CHECK(!pl_on(PL_LSLEEP), "light sleep not quarantined after a Stop 2 fault");
    CHECK(pl_on(PL_CLK_CRUISE), "an unrelated feature was quarantined");
    char t[1024];
    int n = pl_crash_text(t, sizeof t);
    CHECK(n > 0 && strstr(t, "quarantined=0001") && strstr(t, "ls_in:1000") && strstr(t, "cruise"),
          "crash text: %s", t);

    /* 3. a normal (RAM-kept) restart keeps the quarantine; clearing it brings the feature back */
    reset_to(DIAG_RESET_SOFTWARE, STEP_LOOP_UI);
    CHECK(!pl_on(PL_LSLEEP), "quarantine lost over a restart");
    pl_clear_quarantine();
    CHECK(pl_on(PL_LSLEEP), "clear quarantine");

    /* 4. brownout with lean PWM on: lean goes first; with only the lease: the lease */
    cfg.lab_mask = PL_MASK_ALL;
    pl_event(PLE_PWM_OFF, 0);
    reset_to(DIAG_RESET_BROWNOUT, STEP_DECODE);
    CHECK(!pl_on(PL_PWM_LEAN) && pl_on(PL_PWM_LEASE), "brownout with lean: %04X", pl_quarantined());
    pl_clear_quarantine();
    cfg.lab_mask = PL_MASK_DEFAULT;
    pl_event(PLE_PWM_OFF, 0);
    reset_to(DIAG_RESET_BROWNOUT, STEP_DECODE);
    CHECK(!pl_on(PL_PWM_LEASE), "brownout with lease only: %04X", pl_quarantined());
    pl_clear_quarantine();

    /* 5. a fault inside a panel wait with "sleep in waits" on (the 2.4.1 signature) */
    pl_event(PLE_FEATURES, 0);
    reset_to(DIAG_RESET_FAULT, STEP_EINK_PART_WAIT);
    CHECK(!pl_on(PL_WFI_WAITS), "WFI not quarantined after a panel-wait fault");
    pl_clear_quarantine();

    /* 6. a crash in a step whose feature was OFF does not quarantine anything */
    cfg.lab_mask = (uint16_t)(PL_MASK_DEFAULT & ~(1u << PL_EINK_DMA));
    pl_event(PLE_FEATURES, 0);
    reset_to(DIAG_RESET_FAULT, STEP_PL_EINK_DMA);
    CHECK(pl_quarantined() == 0, "quarantined a feature that was off: %04X", pl_quarantined());
    cfg.lab_mask = PL_MASK_DEFAULT;

    /* 7. every power-lab step maps to its feature */
    static const struct { diag_step_t s; pl_feature_t f; } map[] = {
        { STEP_PL_LSLEEP, PL_LSLEEP }, { STEP_PL_WAKE, PL_LSLEEP }, { STEP_PL_CLOCK, PL_CLK_CRUISE },
        { STEP_PL_PWM, PL_PWM_LEASE }, { STEP_PL_HSI48, PL_HSI48_GATE },
        { STEP_PL_CODEC_STBY, PL_CODEC_STBY }, { STEP_PL_CODEC_WAKE, PL_CODEC_STBY },
        { STEP_PL_EINK_DMA, PL_EINK_DMA },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
        pl_clear_quarantine();
        pl_event(PLE_FEATURES, 0);
        reset_to(DIAG_RESET_FAULT, map[i].s);
        CHECK(pl_quarantined() == (1u << map[i].f), "step %d -> %04X", map[i].s, pl_quarantined());
    }
    pl_clear_quarantine();
    pl_poll();                                   /* drain what the boots queued */
    flen[0] = flen[1] = 0;

    /* 8. CSV: header once, one row per write; the log gets failures and quarantines */
    pl_quarantine(PL_HSI48_GATE);
    pl_write_row_now(); pl_poll();
    now_ms += 1000; pl_write_row_now(); pl_poll();
    int headers = 0, rows = 0;
    for (char *p = files[0]; (p = strstr(p, "\n")); p++) rows++;
    for (char *p = files[0]; (p = strstr(p, "uptime_s")); p++) headers++;
    CHECK(headers == 1 && rows == 3, "csv: %d headers, %d lines\n%s", headers, rows, files[0]);
    CHECK(strstr(files[0], "3912,-123,55") != NULL, "csv battery fields:\n%s", files[0]);
    CHECK(strstr(files[1], "quarantine HSI48 on demand") != NULL, "log lacks the quarantine:\n%s", files[1]);
    /* nothing is written while the card is away (USB storage, no card) */
    size_t before = flen[0];
    mounted = false; pl_write_row_now(); pl_poll(); mounted = true;
    CHECK(flen[0] == before, "wrote without a mounted card");

    printf(fails ? "POWERLAB HOST TEST FAILED (%d)\n" : "POWERLAB HOST TEST PASSED\n", fails);
    return fails != 0;
}
