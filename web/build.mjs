// npm run build    -> dist/, what GitHub Pages serves
// npm run dev      -> http://localhost:8000 with live reload and the tuning panel
// npm run preview  -> preview/, with the tuning panel and the models inside the script, for hosts that don't serve .glb files
import * as esbuild from 'esbuild';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

process.chdir(path.dirname(fileURLToPath(import.meta.url)));
const serve = process.argv.includes('--serve'), preview = process.argv.includes('--preview');
const out = preview ? 'preview' : 'dist';
for (const [f, how] of [['emulator.js', 'npm run emulator'], ['chip.wasm', 'npm run chip'], ['firmware.bin', 'npm run firmware'], ['papermp3.glb', ''], ['board.glb', '']])
  if (!fs.existsSync(`public/${f}`)) { console.error(`public/${f} is missing.${how ? ` Run "${how}" first.` : ''}`); process.exit(1); }

const options = {
  entryPoints: { site: 'src/main.js', 'chip-worker': 'src/chip-worker.js' }, outdir: out, bundle: true, format: 'esm', target: 'es2022', minify: !serve, sourcemap: serve,
  define: { PREVIEW: String(preview || serve) }, logLevel: 'info', publicPath: '.',
  loader: { '.jpg': 'file', '.mp3': 'file', '.woff2': 'file', '.wasm': 'file', '.glb': preview ? 'binary' : 'file', '.bin': preview ? 'binary' : 'file' },
  assetNames: 'assets/[name]-[hash]',
};
fs.rmSync(out, { recursive: true, force: true }); fs.mkdirSync(out, { recursive: true });
if (serve) {
  fs.copyFileSync('index.html', `${out}/index.html`);
  const ctx = await esbuild.context({ ...options, banner: { js: "new EventSource('/esbuild').addEventListener('change', () => location.reload());" } });
  await ctx.watch(); const { port } = await ctx.serve({ servedir: out, port: 8000 });
  fs.watch('index.html', () => fs.copyFileSync('index.html', `${out}/index.html`));
  console.log(`Open http://localhost:${port}`);
} else {
  await esbuild.build(options);
  fs.copyFileSync('index.html', `${out}/index.html`);
}
