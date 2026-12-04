# Display drive (2.7.0): where the code comes from and how to keep it in step

The player's panel code is a fork of the display driver of **InkBoy** (MIT, [github.com/kuslota/InkBoy](https://github.com/kuslota/InkBoy)), taken through the **display-test firmware** (`../display test firmware`, dt-0.2.1), which ported it to this board and measured it on the glass. Upstream InkBoy was checked again on 2026-11-12: its last commit is from 2026-10-22, before the display-test port, so there is nothing newer to pick up.

## File map

| Player file | Comes from | State |
|---|---|---|
| `drivers/ssd1681_fast/ssd1681_fast.c`, `.h` | display test `components/ssd1681_fast` (InkBoy + `PORT:` changes) | display-test file **minus the OTP reference refreshes and command 0x1A (player 2.8.0)** |
| `drivers/ssd1681_fast/ssd1681_port_stm32.c`, `ssd1681_port.h` | display test | **identical** |
| `drivers/ssd1681_fast/ssd1681_vendor_tables.h`, `ssd1681_gray_waveform.h` | InkBoy | **identical** (Waveshare tables, see `THIRD_PARTY_NOTICES.md`) |
| `drivers/inkboy/fast_display.c`, `.h` | InkBoy `main/fast_display.c` (display-test copy) | **2.9.0: both drives.** The pulse counters are a static object instead of a heap block. The grayscale plan lives in memory the caller lends (`fast_display_set_gray_workspace`), not on the heap. No history and no weak W>L buffers (history_mode 0, weak_wl 0). The follow-up masks are in SRAM4. Everything else is InkBoy's, line for line |
| `drivers/inkboy/gray_plan.c`, `.h`, `gray_config.h`, `gray_adaptive.h`, `game_view.h` | display test `main/` | **identical**, except that `game_view.h` drops the unused fill-screen helpers |
| `drivers/inkboy/gray_plan_parallel.c`, `.h` | display test (single-core stand-in) | **identical** |
| `drivers/inkboy/drive_counters.c`, `.h` | display test (InkBoy + edge halo) | halo scratch moved from three static 5 KB planes into the caller's mask buffers; otherwise identical |
| `drivers/inkboy/display_mode.h` | InkBoy | **identical** |
| `Core/esp_compat/*` | display test `components/esp_compat` | **identical** |
| `drivers/eink.c`, `.h` | new | the player's `eink_*` calls on top of the driver |
| `drivers/sdcard.c`, `.h` | display test `components/drivers` | **identical** |
| `drivers/buttons.c`, `.h` | display test | plus the SW2 + SW3 chord event and `buttons_press_mode()` |
| `app/flash_store.c`, `.h` | display test `main/flash_store.c` | **identical** (the player's records use layout id 0x2701, the display test's 0x0201, so each ignores the other's) |
| `Core/Src/diag.c` NMI handler | display test `components/board/src/diag.c` | same change |
| `tools/check_safety.py`, `tools/host_test/host_port.c` | display test | paths adapted; fault switches added to the fake panel |

## Grayscale album art (2.9.0)

Up to 2.8.0 grayscale was left out: InkBoy's planner needs a 104 KB plan, a 120 KB history and 10 KB of follow-up masks, and static RAM was at 99.7 %. 2.9.0 fits it like this:

| Piece | Size | Where |
|---|---|---|
| Plan (`gray_plan_t`) | ~104 KB | **Lent** by the library: its 105 KB build arena is idle outside library builds and the art pass. `library_arena_lend()` → `eink_gray_set_source()` |
| History | 120 KB | **Not used** (history_mode 0). The planner drives with its fixed defaults |
| Follow-up masks | 10 KB | SRAM4 (`.sram4`, NOLOAD), which was unused |
| `pulse_level` table | 20 KB | static RAM. Freed by removing playback's JPEG accumulator (57.6 KB) |

**2.9.1:** the art is 136 × 136 (18 mm), so the view is 144 × 138 at (28, 23). A song change with art on screen is a clean (flashing) refresh: covers replacing covers ghosted through a scan burst. The easter egg (developer mode, About) draws a Mandelbrot set through the same view (`gfx_gray_view_fn`).

**Shades.** The planner has four calibrated true shades: black, dark gray, light gray, white. More levels would need new dose calibration on the glass. The art is error-diffused (serpentine Floyd–Steinberg) onto those four, so smooth tones show as a fine mix of the two nearest shades instead of black and white dots. `gfx_gray_view()` builds the packed view: 136 × 132 at (32, 23), the art plus its 1-px frame, with the frame in true light gray.

**Session rules (eink.c).** One session has one drive mode:
- The **first refresh that shows art** switches to grayscale (one clean refresh). The session then stays grayscale for every screen. Outside the art view the planner drives plain black and white, so menus don't flash.
- **When the library needs its arena** (rebuild or art pass), `library` calls `eink_gray_reclaim()` first. The session ends, and the next refresh starts a dithered one.
- **"Art grayscale" off** ends the session the same way and gives the memory back.
- Ink strength and Edge clean-up apply to the dithered drive only.
- While a gray burst settles, the cruise clock is held at 160 MHz: the planner walks 40,000 pixels per scan pair.

`tools/host_test/test_eink.c` covers each of these against the fake panel: no memory → stays dithered; switch; binary outside the view; menus in the gray session; reclaim; back to gray; setting off.

## Rules the front-end keeps (from the display test's DESIGN.md)

1. **One owner.** `drivers/eink.c` holds the only `ssd1681_handle_t`. 2.8.0: there is only the register drive; the factory (OTP) refreshes were removed.
2. **InkBoy's limits are not touched:** 2402 activations per power-on, a clean refresh every 2400 scans. `eink.c` renews the session (close, open, clean refresh) 96 scans before the limit when the UI asks for a clean refresh, and 24 scans before it in any case.
3. **Faults are faults.** Any driver error closes the device; `eink_service()` re-opens it from a hardware reset with a clean (register) refresh. Two failures ask `power_panel_service()` for one rail cycle.
4. **2.8.0: no factory-waveform path.** The boot screen is the clean refresh; after a fault restart the register drive is used as usual (the restart is in `/crashlog.txt`).
5. **2.8.0: no USB guard.** USB screens use the register drive. The 2.5.1–2.6.2 hang happened under exactly this condition and was never isolated; if it returns, the crash log names the step and the context (`ctx=...usb:msc`).
6. **No command outside the driver.** `eink.c` sends nothing itself; `tools/check_safety.py` enforces it together with InkBoy's command whitelist (0x30, the OTP-programming command, appears nowhere).
7. **Audio and USB keep running** from the driver's wait loops (BUSY waits and millisecond delays) through `eink_set_idle_hook()`, never from inside an SPI transfer.

## How a refresh runs in the fast drive

```
ui_poll()          draws into the framebuffer (1 = white, the driver's own format)
eink_refresh_partial()
    no session yet  ->  clean refresh (starts the session)
    session open    ->  fast_display_update(): ONE ~20 ms scan, returns
eink_service()     every main-loop lap: the next scan while pixels are pending
                   (8 pulses + 1 HOLD scan), boosters off 750 ms after the last (150 ms after a lone bar or status update, 2.8.0)
```

Keys, the decoder and USB are serviced between scans. A frame drawn while a burst is running just replaces the target; pixels that are mid-transition keep their count (InkBoy's drive counters).

## Taking a later InkBoy or display-test change

1. `ssd1681_fast.c`, the vendor tables, `drive_counters.c`: diff against the display-test copy and apply the hunks. Keep the two `PORT (player 2.7.0)` blocks.
2. `fast_display.c`: compare `fast_display_full / update / finish / pending / set_dither_pulses` and `gray_update` with upstream. The `gray_plan*` files are copied as they are.
3. Run `python3 tools/check_safety.py` and `tools/host_test/run.sh`.

## Things only the board can answer

- Whether the fast drive is stable with audio playing (the display test had no audio): watch **About → faults** and `/crashlog.txt`.
- Whether the register drive is stable in USB modes (2.8.0 uses it there; see rule 5).
- Ghosting between clean refreshes with real album art, and the best **Full refresh** setting.
- 2.9.0: how the four gray shades look on this glass without the history, and how long a cover takes to settle (Power lab → **Draw/settle**).
- Battery cost per song change (the display test's NOW PLAYING TEST measures this per method).
