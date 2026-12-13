/**
 * @file    organise.h
 * @brief   Sort loose files in /Music into Artist/Album folders (3.0.0).
 *
 * Settings > System > "Sort Music folder" (settings.txt auto_organise=1).
 * When on, every library update first moves audio files that sit directly
 * in /Music to /Music/<album artist or artist>/<album>/<same file name>,
 * from their tags. Only loose files in /Music itself are touched; anything
 * already in a folder stays where it is.
 *
 * A move is a rename on the card: only the folder entry moves, never the
 * data, so it is quick and needs no free space. Names are made safe for
 * Windows / macOS (\ / : * ? " < > | become _, no trailing dots or spaces)
 * and shortened (whole characters only) so the path stays within the
 * player's 254-byte limit; a name already taken gets " (2)" etc.
 * Playlists in /Playlists that point at a moved file are rewritten.
 * Files that can't be moved stay put and are listed in the library check.
 */
#ifndef ORGANISE_H
#define ORGANISE_H

#include <stdbool.h>
#include <stdint.h>

#define ORGANISE_NOTSORTED "0:/.eplayer/notsorted.txt"   /* reason<TAB>path */

bool organise_needed(void);              /* loose audio files in /Music?   */
bool organise_begin(void);
/* One slice: 1 = done, 0 = call again, -1 = stopped (card error).        */
int  organise_step(uint32_t budget_ms);
void organise_abort(void);
void organise_counts(uint32_t *moved, uint32_t *failed);

#endif /* ORGANISE_H */
