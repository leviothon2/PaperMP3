// npm run build    -> dist/, what GitHub Pages serves
// npm run dev      -> http://localhost:8000 with live reload and the tuning panel
// npm run preview  -> preview/PaperMP3_site_preview.html, one file with everything inside and the tuning panel
import * as esbuild from 'esbuild';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

process.chdir(path.dirname(fileURLToPath(import.meta.url)));
const serve = process.argv.includes('--serve'), preview = process.argv.includes('--preview');
const out = preview ? 'preview' : 'dist';
for (const f of ['public/emulator.js', 'public/emulator.wasm', 'public/papermp3.glb'])
  if (!fs.existsSync(f)) { console.error(`${f} is missing. Run "npm run emulator" first (needs Emscripten).`); process.exit(1); }

const options = {
  entryPoints: { site: 'src/main.js' }, outdir: out, bundle: true, format: 'esm', target: 'es2022', minify: !serve, sourcemap: serve,
  define: { PREVIEW: String(preview || serve) }, logLevel: 'info', publicPath: '.',
  loader: { '.jpg': preview ? 'dataurl' : 'file', '.woff2': preview ? 'dataurl' : 'file', '.glb': preview ? 'binary' : 'file', '.wasm': preview ? 'binary' : 'file' },
  assetNames: 'assets/[name]-[hash]',
};
fs.rmSync(out, { recursive: true, force: true }); fs.mkdirSync(out, { recursive: true });
if (serve) {
  fs.copyFileSync('index.html', `${out}/index.html`);
  const ctx = await esbuild.context({ ...options, banner: { js: "new EventSource('/esbuild').addEventListener('change', () => location.reload());" } });
  await ctx.watch(); const { port } = await ctx.serve({ servedir: out, port: 8000 });
  fs.watch('index.html', () => fs.copyFileSync('index.html', `${out}/index.html`));
  console.log(`Open http://localhost:${port}`);
} else if (preview) {
  const r = await esbuild.build({ ...options, write: false });
  const js = r.outputFiles.find((f) => f.path.endsWith('.js')).text, css = r.outputFiles.find((f) => f.path.endsWith('.css')).text;
  let html = fs.readFileSync('index.html', 'utf8');
  html = html.replace('<link rel="stylesheet" href="site.css">', () => `<style>${css}</style>`)
    .replace('<script type="module" src="site.js"></script>', () => `<script type="module">${js.replace(/<\/script/g, '<\\/script')}</script>`);
  fs.writeFileSync(`${out}/PaperMP3_site_preview.html`, html);
  console.log(`${out}/PaperMP3_site_preview.html ${(html.length / 1e6).toFixed(1)} MB`);
} else {
  await esbuild.build(options);
  fs.copyFileSync('index.html', `${out}/index.html`);
}
