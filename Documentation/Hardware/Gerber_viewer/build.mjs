// Builds site/index.html, one self-contained page showing every board, from the zips in
// ../Gerber_files. With --previews it writes the PNGs used by the documentation to ../Board_images.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { unzipSync, strFromU8 } from 'fflate';
import stackup from 'pcb-stackup';

const here = path.dirname(fileURLToPath(import.meta.url));
const src = path.join(here, '..', 'Gerber_files');
const boards = [
  { id: 'v2', zip: 'Gerber V2.zip', name: 'Mainboard V2', note: 'Built and tested. This is the board to make.' },
  { id: 'v3', zip: 'Gerber V3.zip', name: 'Mainboard V3', note: 'Not built yet. Needs via-in-pad and factory assembly.' },
  { id: 'v25', zip: 'Gerber V2.5.zip', name: 'Mainboard V2.5', note: 'Unfinished. Do not manufacture.' },
  { id: 'interposer', zip: 'Battery_Interposer.zip', name: 'Battery interposer', note: 'Connects the battery contacts to the mainboard.' },
];
// file name -> [label, type, side, colour, shown at start]; drawn bottom to top in this order
const layers = [
  ['Gerber_BottomPasteMaskLayer.GBP', 'Bottom paste', 'solderpaste', 'bottom', '#8a8f98', false],
  ['Gerber_BottomSolderMaskLayer.GBS', 'Bottom mask openings', 'soldermask', 'bottom', '#8e5bd0', false],
  ['Gerber_BottomSilkscreenLayer.GBO', 'Bottom silkscreen', 'silkscreen', 'bottom', '#c9b458', false],
  ['Gerber_BottomLayer.GBL', 'Bottom copper', 'copper', 'bottom', '#3f7fe0', true],
  ['Gerber_InnerLayer4.G4', 'Inner copper 4', 'copper', 'inner', '#d07a3a', false],
  ['Gerber_InnerLayer3.G3', 'Inner copper 3', 'copper', 'inner', '#b0508c', false],
  ['Gerber_InnerLayer2.G2', 'Inner copper 2', 'copper', 'inner', '#3f9d55', false],
  ['Gerber_InnerLayer1.G1', 'Inner copper 1', 'copper', 'inner', '#a8814f', false],
  ['Gerber_TopLayer.GTL', 'Top copper', 'copper', 'top', '#e0443f', true],
  ['Gerber_TopSolderMaskLayer.GTS', 'Top mask openings', 'soldermask', 'top', '#d06bb8', false],
  ['Gerber_TopPasteMaskLayer.GTP', 'Top paste', 'solderpaste', 'top', '#aab0ba', false],
  ['Gerber_TopSilkscreenLayer.GTO', 'Top silkscreen', 'silkscreen', 'top', '#f2e9b0', true],
  ['Gerber_BoardOutlineLayer.GKO', 'Board outline', 'outline', 'all', '#ffffff', true],
  ['Drill_PTH_Through.DRL', 'Plated holes', 'drill', 'all', '#40d0d0', true],
  ['Drill_PTH_Through_Via.DRL', 'Vias', 'drill', 'all', '#7fe0e0', true],
  ['Drill_NPTH_Through.DRL', 'Unplated holes', 'drill', 'all', '#ff9d5c', true],
];
const MM = { mm: 1, in: 25.4 };

async function build(b) {
  const files = unzipSync(fs.readFileSync(path.join(src, b.zip)));
  const used = layers.filter(([f]) => files[f]);
  const unknown = Object.keys(files).filter((f) => /^(Gerber_InnerLayer|Drill_)/.test(f) && !layers.some(([l]) => l === f));
  if (unknown.length) throw new Error(`${b.zip}: add these files to the layer list: ${unknown.join(', ')}`);
  const out = await stackup(
    used.map(([filename, , type, side]) => ({ filename, gerber: strFromU8(files[filename]), type, side })),
    { id: b.id, outlineGapFill: 0.05,
      color: { fr4: '#6b5a3a', cu: '#c9a45c', cf: '#d9b365', sm: 'rgba(14,20,28,0.88)', ss: '#f4f4f0', sp: 'rgba(0,0,0,0)', out: '#000' } });
  // one SVG with every layer in millimetres, so the layers line up
  let box = [Infinity, Infinity, -Infinity, -Infinity];
  const groups = used.map(([file, label, , , colour, on], i) => {
    const l = out.layers.find((x) => x.filename === file);
    const c = l.converter, k = MM[c.units] / 1000, [x, y, w, h] = c.viewBox;
    if (w && /Outline/.test(file)) box = [x * k, y * k, (x + w) * k, (y + h) * k];
    return { label, colour, on, svg: `<defs>${c.defs.join('')}</defs><g transform="scale(${k})">${c.layer.join('')}</g>` };
  });
  const [x0, y0, x1, y1] = box, m = 1.5;
  const view = [x0 - m, -(y1 + m), x1 - x0 + 2 * m, y1 - y0 + 2 * m];
  return { ...b, size: `${(x1 - x0).toFixed(1)} × ${(y1 - y0).toFixed(1)} mm`,
    copper: used.filter((l) => l[2] === 'copper').length, top: out.top.svg, bottom: out.bottom.svg, view, layers: groups };
}

const built = [];
for (const b of boards) { built.push(await build(b)); console.log(`${b.name}: ${built.at(-1).size}, ${built.at(-1).copper} copper layers`); }

const json = JSON.stringify(built).replace(/</g, '\\u003c');
const page = fs.readFileSync(path.join(here, 'template.html'), 'utf8');
fs.mkdirSync(path.join(here, 'site'), { recursive: true });
fs.writeFileSync(path.join(here, 'site', 'index.html'), page.replace('/*BOARDS*/', () => json));

if (process.argv.includes('--previews')) {
  const { Resvg } = await import('@resvg/resvg-js');
  const dir = path.join(here, '..', 'Board_images');
  fs.mkdirSync(dir, { recursive: true });
  for (const b of built) for (const side of ['top', 'bottom']) {
    const r = new Resvg(b[side], { background: '#f1f0ec', fitTo: b.id === 'interposer' ? { mode: 'width', value: 700 } : { mode: 'height', value: 1100 } });
    fs.writeFileSync(path.join(dir, `${b.id}_${side}.png`), r.render().asPng());
  }
}
