#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Where a packed game image (four pixels/byte, leftmost pixel in the low two bits) sits on the
 * 200x200 panel. x and width are multiples of 4. */
typedef struct { uint8_t x, y, width, height; } game_view_t;
#define GAME_VIEW_CLASSIC ((game_view_t){20, 28, 160, 144})
/* 1.25x nearest neighbour: every fourth source pixel and row is doubled. */
#define GAME_VIEW_FILL ((game_view_t){0, 10, 200, 180})
#define GAME_VIEW_MAX_BYTES (200 * 180 / 4)

/* A zeroed view means the classic 160x144 viewport. */
static inline game_view_t game_view_or_classic(game_view_t v) { return v.width ? v : GAME_VIEW_CLASSIC; }
static inline bool game_view_equal(game_view_t a, game_view_t b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

/* PORT (player 2.9.0): InkBoy's fill-screen helpers (game_view_scale ...) are not used. */
