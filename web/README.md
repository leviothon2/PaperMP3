# Launch page

The site at <https://leviothon2.github.io/PaperMP3/>. It shows the V2 player in 3D and runs the real menu code on its screen. GitHub builds and publishes it after a push to `main`.

## Change it

1. Install [Node.js](https://nodejs.org) and [Emscripten](https://emscripten.org/docs/getting_started/downloads.html).
2. In this folder, run `npm ci`, `npm run emulator`, `npm run chip` and `npm run firmware`. The last one downloads the 3.1.0 release.
3. Run `npm run dev` and open <http://localhost:8000>.

A "Tune this page" panel sets the colours, light, camera and text. Copy its settings into `site.config.json` to keep them. The published page doesn't show the panel.

## What's here

| Path | Contents |
|---|---|
| `index.html`, `src/` | The page, the board page and the sandbox |
| `site.config.json` | Colours, light, camera positions and text changes |
| `emulator/` | Stand-ins for the hardware, so the firmware's menu, font, button and EQ code runs on the main page |
| `chip/` | The emulated board that runs a whole firmware file in the sandbox |
| `audio/` | Music and podcasts, with [credits](audio/README.md) |
| `public/papermp3.glb`, `public/board.glb` | The 3D models |
| `src/board-data.json` | Parts, pads, connections and copper of the V2 mainboard |
| `model/` | Scripts that made the models and the board data |

## The model

The case, mainboard and battery board come from the project's STEP files. The battery, microSD card, screws, magnets, standoffs, inserts, headphone jack and USB-C port are modelled from their sizes. The volume rocker is scaled from a photo, using the 10 mm between the holes in the case.

`model/build_model.py` needs [cadquery-ocp](https://pypi.org/project/cadquery-ocp/) and these files in `model/src/`: `case.step`, `pcb.step`, `interposer.step` and `display.step`. Only the case is in this repository. `model/compress.sh` then shrinks the result. `model/extract_board.py` reads the EasyEDA project.

## Credits

The browser version of the firmware builds on work by [OpenToInnovate](https://github.com/OpenToInnovate/PaperMP3).
The page uses [three.js](https://threejs.org) (MIT) and the [Archivo](https://github.com/Omnibus-Type/Archivo) typeface (SIL Open Font License 1.1).
