/* PORT: single-core stand-in for InkBoy's two-core grayscale planner (see the header). */
#include "gray_plan_parallel.h"

bool gray_plan_parallel_init(void) { return false; }
void gray_plan_parallel_deinit(void) { }
size_t gray_plan_parallel_acceleration_bytes(void) { return 0; }
bool gray_plan_parallel_active(void) { return false; }

void gray_plan_parallel_seed(gray_plan_t *p, const uint8_t *binary) { gray_plan_seed(p, binary); }
void gray_plan_parallel_target(gray_plan_t *p, const uint8_t *binary, const uint8_t *game)
{
    gray_plan_target(p, binary, game);
}
unsigned gray_plan_parallel_masks(const gray_plan_t *p, uint8_t *black, uint8_t *white)
{
    return gray_plan_masks(p, black, white);
}
unsigned gray_plan_parallel_prepare(gray_plan_t *p, const uint8_t *binary, const uint8_t *game,
                                    uint8_t *black, uint8_t *white)
{
    return gray_plan_prepare(p, binary, game, black, white);
}
unsigned gray_plan_parallel_prepare_pair(gray_plan_t *p, const uint8_t *binary, const uint8_t *game,
                                         uint8_t *black, uint8_t *white, uint8_t *follow_black,
                                         uint8_t *follow_white, unsigned hold_mask)
{
    return gray_plan_prepare_pair(p, binary, game, black, white, follow_black, follow_white, hold_mask);
}
void gray_plan_parallel_complete(gray_plan_t *p, const uint8_t *black, const uint8_t *white)
{
    gray_plan_complete(p, black, white);
}
void gray_plan_parallel_complete_pair(gray_plan_t *p, const uint8_t *black, const uint8_t *white,
                                      const uint8_t *follow_black, const uint8_t *follow_white)
{
    gray_plan_complete_pair(p, black, white, follow_black, follow_white);
}
