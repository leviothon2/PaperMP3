# Launch page

The site at <https://leviothon2.github.io/PaperMP3/>. It shows the V2 player in 3D and runs the real menu code on its screen. GitHub builds and publishes it after a push to `main`.

## Change it

1. Install [Node.js](https://nodejs.org) and [Emscripten](https://emscripten.org/docs/getting_started/downloads.html).
2. In this folder, run `npm ci`, `npm run emulator`, `npm run chip` and `npm run firmware`. The last one downloads the 3.1.0 release.
3. Run `npm run dev` and open <http://localhost:8000>.

Colours, light and camera positions are in `site.config.json`. The text is in `index.html`.

## What's here

| Path | Contents |
|---|---|
| `index.html`, `src/` | The page and the sandbox |
| `site.config.json` | Colours, light and camera positions |
| `emulator/` | Stand-ins for the hardware, so the firmware's menu, font, button and EQ code runs on the main page |
| `chip/` | The emulated board that runs a whole firmware file in the sandbox |
| `audio/` | Music and podcasts, with [credits](audio/README.md) |
| `public/papermp3.glb` | The 3D model |
| `images/case.jpg` | The printed parts, rendered from that model |
| `model/` | Scripts that made the model |

## The model

The case, mainboard and battery board come from the project's STEP files. The battery, microSD card, screws, magnets, standoffs, inserts, headphone jack, USB-C port and display connector are modelled from datasheets, footprints and photos. The volume rocker is scaled from a photo, using the 10 mm between the holes in the case.

`model/build_model.py` needs [cadquery-ocp](https://pypi.org/project/cadquery-ocp/) and these files in `model/src/`: `case.step`, `pcb.step`, `interposer.step` and `display.step`. Only the case is in this repository. `model/compress.sh` then shrinks the result.

## Credits

The browser version of the firmware builds on work by [OpenToInnovate](https://github.com/OpenToInnovate/PaperMP3).
The page uses [three.js](https://threejs.org) (MIT) and the [Archivo](https://github.com/Omnibus-Type/Archivo) typeface (SIL Open Font License 1.1).
