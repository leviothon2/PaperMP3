# Notes for the revision after 2.8.0-powerlab

From testing 2.8.0-powerlab on the board (2026-12-04, all lab features on, no crashes in the first 2 minutes).

## Now Playing layout
- Album art bigger: 125x125 or 130x130 instead of 120x120 (`ART_SIZE` in `audio/tags.h`, `ART_X`/`ART_Y` and the Now Playing gaps in `app/ui.c`).
- There is still empty space below the art: fill it (re-balance art, title and progress bar).

## Songs with album art take ~3 s to load when skipping
- Likely cause: the cover is decoded (picojpeg) at whatever clock the main loop is on. While an MP3 plays, that is the 48 MHz cruise clock, about 3.3x slower than 2.7.1's 160 MHz. The cruise policy doesn't count art decoding as work that needs boost.
- Fix 1 (small): boost to 160 MHz before `tags_read()` and drop back after. Only from the main loop, never from inside the e-ink idle hook (auto-advance can run there).
- Fix 2 (the real one): pre-render the art at library build. Store the 120/130 px image on the card (~3.6-4.2 KB per album at 4 levels); a track change then reads one small file and decodes nothing. This also frees the 56 KB accumulator in `tags.c` (it moves into the library build arena).
- Also: covers smaller than 8x the art size (< 960 px for 120 px art) take picojpeg's full-decode path instead of the fast DC-only "reduce" path, so a 500-900 px cover is the slowest case.

## Still open from the plan
- Grayscale for album art only, planner limited to the art window (~34 KB), shared with the library build arena.
- Flash cuts that don't touch audio quality or decoding: LTO, -Os for cold decoder code only, drop the dr_wav metadata parser, compressed fonts, smaller clock setup code, WARN log level.
