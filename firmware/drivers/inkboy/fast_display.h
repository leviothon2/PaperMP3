#pragma once
#include <stddef.h>
#include "display_mode.h"
#include "game_view.h"
#include "ssd1681_fast.h"

/* InkBoy main/fast_display.h.
 *
 * PORT (player 2.9.0): both drives again. The grayscale planner's 104 KB plan lives in a workspace
 * the caller lends (fast_display_set_gray_workspace); without one, DISPLAY_GRAYSCALE is refused
 * with ESP_ERR_NO_MEM and the caller stays on the dithered drive. History (120 KB) and the weak
 * W>L buffers are not used. */

#define DITHER_PULSES_DEFAULT 8u
#define DITHER_PULSES_MAX 8u

/* A 30 ms lower bound tolerates small per-slot preparation differences without accumulating drift. */
static inline unsigned fast_display_drive_period_us(display_mode_t mode) { return mode == DISPLAY_GRAYSCALE ? 15000 : 30000; }

esp_err_t fast_display_set_dither_pulses(unsigned black, unsigned white);
/* Nonzero while work remains: the pending pixel count, or 1 when only the
 * HOLD ending remains. Zero when settled or context invalid. */
unsigned fast_display_pending(ssd1681_handle_t d);

/* One task/display owner shared by every screen. */
esp_err_t fast_display_full(ssd1681_handle_t d, const uint8_t *frame, display_mode_t mode);
/* Final cleaning only: invalidate the fast context without preparing more scans. */
esp_err_t fast_display_finish(ssd1681_handle_t d, const uint8_t *frame);
esp_err_t fast_display_update(ssd1681_handle_t d, const uint8_t *frame);
/* PORT: forget the owner (the device was destroyed). */
void fast_display_release(void);

/* ---- grayscale (PORT, player 2.9.0) ------------------------------------------------------------- */
size_t fast_display_gray_workspace_bytes(void);
/* Lend (mem) or take back (NULL) the plan's memory. Taking it back during a grayscale session ends
 * the session: the next fast_display_update() fails and the caller must start a new one. */
bool fast_display_set_gray_workspace(void *mem, size_t len);
bool fast_display_gray_mode(void);           /* a grayscale session is open                    */
/* Borrowed packed image (four pixels/byte, leftmost in the low two bits, 0 white .. 3 black) laid
 * out as `view` (x and width multiples of 4); NULL = the binary frame everywhere. */
void fast_display_set_gray_game_view(const uint8_t *packed, game_view_t view);
esp_err_t fast_display_set_gray_strength(unsigned preset);
unsigned fast_display_gray_last_scans(void);
