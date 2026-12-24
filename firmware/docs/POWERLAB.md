# Power lab (2.8.0-powerlab; still in 2.9.x)

2.9.1: Power lab is a developer row. Hold skip + back (SW2 + SW3) for 3 s in Settings or About to show it (see README, Developer mode).

A test build. Every power change in 2.8.0 has its own switch under **Settings → System → Power lab**. That way each change can be measured and blamed or cleared on its own. **All off** gives 2.7.1's power behaviour, but with 2.8.0's display (no factory waveforms).

**Since tested running on the board.** It builds with zero warnings, `tools/check_safety.py` passes, and the host tests pass (`tools/host_test/run.sh`, with a new `test_powerlab.c`). Everything that needs the real chip is listed under "What to watch" below.

## The switches

| Switch | Default | What it does | Undo = 2.7.1 |
|---|---|---|---|
| Sleep between keys | on | Stop 2 when nothing is happening. The picture stays on the panel; the 3.3 V rail, the SD card (clock stopped) and headphone detect stay up. Wakes on any key, headphone plug/unplug, VBUS, card detect, or the RTC heartbeat. SysTick time is advanced by the RTC-measured sleep, so every timer stays right. | WFI with a 1 ms SysTick |
| Codec standby | on | 2 s after the DAC turns off, the CS43131 crystal and the 11.29 MHz CLKOUT stop (MCLK goes to the RCO, HP detect stays on: ~0.58 mW, Table 3-19). They come back (≤ 6.5 ms) before the next stream. | crystal always on |
| BUCK1 PWM on demand | on | nPM1300 BUCK1 forced PWM only around load steps: panel boosters, codec power-up (500 ms), clock switches, USB, and audio playing. Auto (hysteretic) mode otherwise. | PWM whenever awake |
| PWM off in playback | **off** | Also drops PWM during steady playback. This trades brownout margin (BOR ~100 mV under 1.8 V) for current, so turn it on deliberately. A brownout while it is on quarantines it. | — |
| Cruise clock | on | 48 MHz / voltage range 3 (or AHB /4, see below) when nothing needs speed. 160 MHz for USB, library builds, AAC, Opus, DSD, >48 kHz, EQ, resampling and podcast speed. A governor boosts a track whose ring drops under 120 ms at 48 MHz. | 160 MHz always |
| Sleep in waits | on | WFI inside `HAL_Delay`, the panel's millisecond delays and BUSY waits. The 2.4.1 "no WFI" rule came from flash power-down in Sleep, which has been off since 2.4.1. | busy waits |
| Panel DMA | on | The 5000-byte RAM planes go to the panel by GPDMA1 channel 1 while the CPU sleeps. Commands stay polled. | polled SPI |
| HSI48 on demand | on | The 48 MHz oscillator (SDMMC + USB kernel clock) runs only during card access (off 100 ms after) and while USB storage/DAC is up. | always on |
| Short booster tail | on | Panel boosters off 150 ms after a lone update (progress bar, status bar) instead of 750 ms. Key scrolling keeps 750 ms. | 750 ms |

| Setting | Options | Default |
|---|---|---|
| DAC off after pause | 3 / 5 / 10 / 30 s | 5 s (2.7.1: 30 s) |
| Progress bar step | 5 / 8 / 10 s | 10 s (2.7.1: 4 s). The bar is only redrawn when it grows by a pixel |
| Battery poll | 1 / 5 / 10 / 30 s | 30 s (10 s at most while charging). Covers the status-bar icon and the fuel gauge |
| Sleep heartbeat | 250 ms / 1 s / 5 s | 1 s |
| Cruise clock | 48 MHz (PLL, range 3) / AHB /4 (40 MHz, range 1) | 48 MHz. AHB /4 is the fallback if range switching misbehaves |

Also new, outside the lab: **Settings → Playback → Headphones: IEM/portable / 600+ ohm**. This sets the CS43131's class-H high-voltage mode (HV_EN). Per DS1155F2 §7.5.10, HV_EN is for loads of 600 Ω and above and needs VP ≥ 3.3 V. 2.7.1 always had it on; 2.8.0 defaults to off. It takes effect at the next amp power-up (next song, or play after the DAC went off).

## Crash handling for everything new

- **Breadcrumbs.** Each feature has its own step (`STEP_PL_*` in `diag.h`). A fault, Error_Handler, brownout or hang inside it is named in `/crashlog.txt`.
- **Hangs.** If the reboot keys (vol− + vol+ for 5 s) have to rescue a main loop that never answered, the reset is now logged as **"Hang (reset by keys)"**, with the step it was stuck in. In 2.7.1 it was a plain button reset and was not logged.
- **Flight recorder.** A 32-entry ring in `.noinit` RAM keeps the last power events across the reset: light sleep in/out with the wake source, clock switches, PWM on/off, HSI48, codec standby/wake, DMA failures. The crash line gets: `lab=` (features on), `quarantined=`, `prev_lab=` (features on when it crashed), `ctx=clk:...,usb:...,player:...` and the last 12 events as `time:event:arg`.
- **Quarantine.** At the next boot, the feature whose step the crash happened in is switched off. Other triggers:
  - a brownout quarantines lean PWM, or the PWM lease if lean was off;
  - a fault or hang inside a panel wait quarantines "Sleep in waits";
  - failures quarantine their own feature: clock switch refused, panel DMA error, codec crystal not restarting, SD error while HSI48 is gated, RTC wake-up timer refused.

  A quarantined feature shows **QUARANT.** on the lab page; choosing it switches it back on. "Power lab" in Settings shows "! check" while anything is quarantined.
- **/powerlab.log.** One line per failure, quarantine (with the feature's name), governor boost and lab change.
- **/powerlab.csv.** One row every 5 minutes and on every lab change. Columns:
  - uptime, features, quarantine, player state;
  - battery mV, IBAT (0.1 mA), battery %;
  - window length;
  - share of the window (per mille) in light sleep, boost clock, BUCK1 PWM, HSI48 on and panel boosters on;
  - wake counts by source;
  - switch and failure counts.

## 2.9.0 additions

**Lab page → LAST TRACK CHANGE (ms):**
- **Tags/art/open:** reading the tags, loading the cached cover, opening the decoder.
- **Draw/settle:** drawing Now Playing, then the panel burst until it settles.
- **Art pass ok/fail:** covers written / failed in the last art pass (shows the pass's % while it runs).
- **Panel drive:** grayscale or dithered.

**/powerlab.log** also gets one line per track change for each of `track_tags_ms`, `track_art_ms`, `track_open_ms`, `track_draw_ms` and `track_settle_ms`. It also logs `art_pass_written` / `art_pass_failed` at the end of a pass, and `panel_grayscale 1/0` when the drive mode changes.

**Breadcrumbs:** `STEP_ART_FIND / DECODE / WRITE` (art pass), `STEP_ART_LOAD` (playback), `STEP_GRAY_PLAN / SCAN / SWITCH` (grayscale drive). A crash or hang in any of them is named in `/crashlog.txt`.

**Clock and sleep:** the art pass counts as library work. It keeps the 160 MHz clock and blocks light sleep and system sleep until it ends. A settling grayscale burst also keeps 160 MHz.

## How to measure

1. Replace the battery with a source-meter (Nordic PPK2 in source mode at 3.7 V, or a bench supply with a µCurrent). The nPM1300's IBAT only resolves ~1 mA, which is too coarse for the idle cases.
2. For each state below, use **All off** first (2.7.1 baseline), then **All features on**. Then switch one feature at a time to see what each is worth. Every change writes a CSV row, so the meter trace and the CSV line up by time.
   - menu idle, no key presses, 60 s;
   - a key every 10 s for 2 minutes;
   - paused for 1 minute;
   - MP3 playing on Now Playing with IEMs, 5 minutes;
   - FLAC playing;
   - AAC playing (should stay boosted);
   - USB storage.
3. Datasheet estimates to compare against (battery side, see the chat for the full table):
   - menu idle with a key every 10 s: ~7.9 mA → ~0.74 mA;
   - MP3 playing: ~18 mA → ~11.4 mA.

   The least certain number is BUCK1 forced PWM (~3 mA guessed). Measure it first: All off, then only "BUCK1 PWM on demand".

## What to watch (board-only questions)

- **Light sleep.**
  - Does every key wake it and act on the first press? Does the reboot chord still work?
  - Are wakes with no known source rare (`?` on the lab page, `ls_nosrc` in the log)?
  - Do the sleep timer and the deep-sleep timeout still fire on time?
- **Codec standby.** Headphone plug/unplug must still be reported with the crystal off. This is the same open point as the 2.7.x README item for system sleep. Any pop on resume?
- **Cruise clock.**
  - No clicks during MP3/FLAC playback at 48 MHz (lab page: "gov" stays 0, CSV `gov_boosts`).
  - Clock switches with audio running.
  - The panel SPI drops to 12 MHz at 48 MHz; menus should still feel the same.
- **PWM lease.** Brownouts (About → Last reset) during panel refreshes, track starts, or plugging USB.
- **HSI48 on demand.** SD errors after idle periods (the log shows `hsi48_fail 1` and quarantines it).
- **Panel DMA.** `dma_fail` in the log; any panel fault in About.
- **No factory waveforms.** The USB storage screen with the register drive (the 2.5.1–2.6.2 hang). Boot and wake are a clean refresh now, so a short flash is expected.
