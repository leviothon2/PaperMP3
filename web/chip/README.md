# The sandbox's emulated board

Runs a complete firmware file in the browser: the same `.bin` you would flash.

| File | Contents |
|---|---|
| `cpu.c` | Arm Cortex-M33 interpreter, with the DSP and floating-point instructions |
| `soc.c` | The STM32U575 parts this firmware uses, and the chips around it: SSD1681 e-paper controller, nPM1300 power chip, CS43131 DAC and an SD card |
| `card.c` | Makes a FAT32 card with the demo songs and your own files |
| `test/run.c` | Runs a firmware file without a browser and saves the screen |
| `test/compare_unicorn.py` | Compares the processor with [Unicorn](https://www.unicorn-engine.org) on random instructions |

## Limits

- USB isn't emulated, so the player never sees a cable.
- The processor runs at about 80 million instructions a second, slower than the real one, so that slow computers keep up.
- The ink moves at a guessed speed. Ghosting and temperature aren't modelled.
- The battery always reads 3.95 V.
- A firmware that uses other peripherals of the STM32U575 may stop. The log shows what it was doing.

It is useful for checking menus, files and decoding before flashing. It can't replace a test on the board.

## Test

```
gcc -O2 -o run test/run.c cpu.c soc.c card.c -lm
./run firmware.bin 10 screen.pgm sssp song.mp3=Music/song.mp3
pip install unicorn && python3 test/compare_unicorn.py
```
