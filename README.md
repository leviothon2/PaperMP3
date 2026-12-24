# PaperMP3

[![Firmware build](https://github.com/leviothon2/PaperMP3/actions/workflows/firmware.yml/badge.svg)](https://github.com/leviothon2/PaperMP3/actions/workflows/firmware.yml)

A pocket e-ink music player with a hi-fi DAC, a swappable camera battery and an estimated 35 hours of playback.

<img src="Documentation/Images/player-in-hand.jpg" alt="PaperMP3 held in one hand with earphones plugged in, showing the main menu" width="720">

[**Try it in your browser**](https://leviothon2.github.io/PaperMP3/) · [Download firmware](https://github.com/leviothon2/PaperMP3/releases) · [Build guide](Documentation/Assembly_Instructions.md) · [Parts list](Documentation/Hardware/BOM/README.md) · [Board viewer](https://leviothon2.github.io/PaperMP3/boards/) · [All screens](Documentation/Firmware/Renders/README.md) · [OSHWLab](https://oshwlab.com/p19lgod/project_dcujfckz)

| | |
|---|---|
| Processor | STM32U575RGT6 (Cortex-M33), running at 1.8 V |
| Audio | CS43131 DAC with Class-H headphone amp, 3.5 mm jack |
| Formats | MP3, AAC/M4A, FLAC, WAV, Opus, DSD64 and DSD128 (as DoP) |
| Display | 1.54" e-paper, 200 × 200 |
| Power | nPM1300 PMIC (charger, fuel gauge, two bucks) and TPS7A20 low-noise LDO |
| Battery | Sony NP-BJ1 (700 mAh) or Nikon EN-EL19, swapped without tools |
| Storage | microSD, swapped without tools |
| USB-C | Charging and USB storage |
| Cost | About £50 in parts, if you already have a 3D printer |

**Status:** the V2 board is built and working, and every feature of firmware 3.1.0 has been tested on it.

## What it does

| <img src="Documentation/Firmware/Renders/main_menu.png" width="190" alt="Main menu"> | <img src="Documentation/Firmware/Renders/now_playing.png" width="190" alt="Now playing screen with album art"> | <img src="Documentation/Firmware/Renders/quick_menu.png" width="190" alt="Quick menu with sleep timer and queue"> | <img src="Documentation/Firmware/Renders/podcasts.png" width="190" alt="Podcast list with time left"> |
|---|---|---|---|
| Main menu | Now playing | Quick menu | Podcasts |

- **Music library:** browse by song, album, artist or playlist, built from the tags in your files.
- **Album art** in four shades of gray, from JPEG or PNG covers.
- **Sound:** gapless playback and a 10-band EQ. The 44.1 kHz and 48 kHz families both play natively, so most files aren't resampled.
- **Podcasts:** every episode remembers its position, with speeds from 0.8x to 2x.
- **Quick menu:** sleep timer, loop and the queue, without leaving the song.
- **Five buttons:** skip, back, play/pause, volume up and volume down. Double-press play/pause to go back.
- **Everything stays on the card:** music, playlists and a plain `settings.txt`, so they survive a firmware update or a move to another player.
- **Updates from the SD card**, with automatic rollback if the new version keeps restarting.

The [firmware guide](Documentation/Firmware/README.md) explains every setting.

## Build your own

1. Order the **V2** boards using the [Gerber files](Documentation/Hardware/Gerber_files/README.md) and the parts on the [parts list](Documentation/Hardware/BOM/README.md).
2. Print the case from the [CAD files](Documentation/CAD/README.md).
3. Flash the `.hex` from [Releases](https://github.com/leviothon2/PaperMP3/releases) over SWD before you assemble it, because the SWD pins are under the display. **V2 uses 1.8 V logic, so use a probe that supports 1.8 V or a level shifter.** See [Flashing](firmware/BUILDING.md).
4. Follow the [assembly guide](Documentation/Assembly_Instructions.md).

After that, firmware updates go through the SD card.

<img src="Documentation/Images/parts-laid-out.jpg" alt="All the parts laid out: case, board, display, back cover, subframe, buttons, screws, microSD card and battery" width="720">

## Hardware

| <img src="Documentation/Hardware/Board_images/v2_top.png" width="230" alt="Top of the V2 board"> | <img src="Documentation/Hardware/Board_images/v2_bottom.png" width="230" alt="Bottom of the V2 board"> |
|---|---|
| V2, display side | V2, component side |

| Board | Status |
|---|---|
| V1 | Scrapped after power problems |
| **V2** | **Built and tested. This is the one to make** |
| V2.5 | Unfinished, a refined V2/cheaper V3 |
| V3 | Designed but not built. Needs via-in-pad and factory assembly |

[Schematics](Documentation/Hardware/Schematics/README.md) · [Gerber files](Documentation/Hardware/Gerber_files/README.md) · [Interactive board viewer](https://leviothon2.github.io/PaperMP3/boards/)

**Audio.** The STM32U575 feeds the CS43131 over I2S. The only crystal in the system (22.5792 MHz) belongs to the DAC, which sets the audio clock, so no jitter from the processor's PLL reaches the signal. That crystal is hard to source, and I plan to replace it with an oscillator.

<img src="Documentation/Images/board-closeup.jpg" alt="Close-up of the processor and the crystal on the V2 board" width="720">

*Macro shots make my soldering look terrible.*

**Power.** The nPM1300 handles charging, the fuel gauge and USB power. A separate low-noise LDO (TPS7A2018) feeds the analogue side of the CS43131. The back cover is held on by magnets, and the battery and microSD card are behind it. It runs on a Sony NP-BJ1 and is also compatible with the Nikon EN-EL19.

<img src="Documentation/Images/battery.jpg" alt="Sony NP-BJ1 battery" width="480">

**Display.** A GooDisplay 1.54" panel. Its driver is a fork of [InkBoy](https://github.com/kuslota/InkBoy), which updates menus without the usual e-ink flash.

## Firmware

The source is in [firmware/](firmware/), with [build steps](firmware/BUILDING.md) and a [changelog](firmware/CHANGELOG.md).

**The code is written with AI (Opus 5.5 and Fable 5.2).** I'm working with a friend on separate, human-written firmware. For now, the AI-written version has worked really well for testing the hardware and trying new features.

## Mistakes and lessons learned

- **V1 (probably) burned the PMIC.** I had the 1.8 V and 3.3 V rails connected to the MOSFET output, which fried the PMIC on that board. V2 connects them to the correct place and has more decoupling capacitors.
- **The 3 ohm pull-up.** On my first V2 board I soldered a 3 ohm resistor where the centre switch's pull-up should go, and got away without killing the PMIC. Replacing it with the correct 47 k fixed things.
- **USB DFU never worked.** I'd planned to flash over USB, but getting into the bootloader is fiddly. SWD and SD card updates are my solution.
- **USB DAC mode was dropped.** It didn't work reliably, so firmware 2.9.5 removed it.
- **Native DSD was dropped.** V0.5 gave up the DAC's dedicated DSD pins to free up board space. DSD now goes out as DoP over the normal I2S link, which covers DSD64 and DSD128 but not DSD256.

<img src="Documentation/Images/dont-steal-music.jpg" alt="Board silkscreen reading Dont steal music" width="480">

## Still to do

- Longer screws (flat countersunk M2 12 mm), with more holes closer to the edge of the board
- Finish V2.5
- Try a 2 MB version of the processor, for more firmware space alongside the backup copy

Questions and feedback are welcome in [Issues](https://github.com/leviothon2/PaperMP3/issues).

## Credits and license

PaperMP3 is released under the [MIT License](LICENSE). The display driver comes from [InkBoy](https://github.com/kuslota/InkBoy) by kuslota. Other libraries and their licenses are listed in [THIRD_PARTY_NOTICES.md](firmware/THIRD_PARTY_NOTICES.md).
