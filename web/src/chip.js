// The emulated board as the page uses it: a screen, buttons, sound and messages.
import wasm from '../public/chip.wasm';
import firmware from '../public/firmware.bin';
import { MUSIC, PODCASTS } from './player.js';
const url = (u) => new URL(u, document.baseURI).href, get = async (u) => { if (typeof u !== 'string') return u; const r = await fetch(url(u)); if (!r.ok) throw new Error(`${u}: ${r.status}`); return new Uint8Array(await r.arrayBuffer()); };
const FLASH = 0x08000000, SIZE = 0x100000;

/** Reads .bin, .hex and .elf files into [offset, bytes] pieces, or throws with a reason to show. */
export function readFirmware(name, d) {
  const v = new DataView(d.buffer, d.byteOffset, d.length); let parts = [];
  if (v.getUint32(0) === 0x7F454C46) {                                              // ELF
    if (d[4] !== 1 || v.getUint16(18, true) !== 40) throw new Error("That file isn't for a 32-bit Arm processor.");
    for (let i = 0, p = v.getUint32(28, true), n = v.getUint16(44, true); i < n; i++, p += v.getUint16(42, true)) { const len = v.getUint32(p + 16, true), at = v.getUint32(p + 12, true); if (v.getUint32(p, true) === 1 && len && at >= FLASH && at < FLASH + SIZE) parts.push([at - FLASH, d.slice(v.getUint32(p + 4, true), v.getUint32(p + 4, true) + len)]); }
  } else if (d[0] === 58) {                                                          // Intel HEX
    let base = 0; const img = new Uint8Array(SIZE).fill(255); let top = 0;
    for (const l of new TextDecoder().decode(d).split(/\r?\n/)) { if (l[0] !== ':') continue; const b = l.slice(1).match(/../g).map((x) => parseInt(x, 16)), at = b[1] << 8 | b[2]; if (b.reduce((a, c) => a + c, 0) & 255) throw new Error('That .hex file is damaged: a checksum is wrong.'); if (b[3] === 4) base = (b[4] << 8 | b[5]) * 65536; else if (b[3] === 0) { const o = base + at - FLASH; if (o >= 0 && o + b[0] <= SIZE) { img.set(b.slice(4, 4 + b[0]), o); top = Math.max(top, o + b[0]); } } }
    if (top) parts = [[0, img.slice(0, top)]];
  } else parts = [[0, d.length > SIZE ? d.slice(0, 0x7E000) : d]];                   // a file above 1 MB is an update bundle: firmware first, then fonts
  const first = parts.find((p) => p[0] === 0)?.[1]; if (!first || first.length < 512) throw new Error('No firmware found at the start of flash (0x08000000).');
  const f = new DataView(first.buffer, first.byteOffset), sp = f.getUint32(0, true), pc = f.getUint32(4, true);
  if (sp < 0x20000000 || sp > 0x28004000 || pc < FLASH || pc >= FLASH + SIZE || !(pc & 1)) throw new Error(`${name} doesn't look like firmware for the STM32U575.`); return parts;
}

export class Chip extends EventTarget {
  constructor() {
    super(); this.canvas = Object.assign(document.createElement('canvas'), { width: 200, height: 200 }); this.ctx = this.canvas.getContext('2d'); this.image = this.ctx.createImageData(200, 200); this.blank(); this.songs = []; this.stat = {}; this.hearing = false; this.name = 'PaperMP3 3.1.0';
  }
  blank() { this.draw(new Uint8Array(40000).fill(245)); }
  draw(px) { const d = this.image.data; for (let i = 0; i < 40000; i++) { const v = px[i] / 255, o = i * 4; d[o] = 30 + v * 194; d[o + 1] = 30 + v * 193; d[o + 2] = 31 + v * 184; d[o + 3] = 255; } this.ctx.putImageData(this.image, 0, 0); this.changed = true; }
  log(text) { this.dispatchEvent(new CustomEvent('log', { detail: text })); }
  async start(progress = () => {}) {                                                 // first use: worker, firmware and a few songs for the card
    const list = [['Night in Venice', 'Music'], ['Be Chillin', 'Music'], ['Isolation Waltz', 'Music'], ['Bleu', 'Music'], ['Slow Screens 3 - Why e-paper waits', 'Podcasts'], ['Tide Tables 19 - Low water', 'Podcasts']]; let n = 0; const tick = (x) => { progress(++n / (list.length + 2)); return x; };
    this.worker = new Worker(url('chip-worker.js'), { type: 'module' }); const ready = new Promise((ok, no) => { this.ok = ok; this.worker.onerror = (e) => no(new Error(e.message || 'the background thread did not start')); });
    this.worker.onmessage = ({ data: d }) => this.on(d); this.worker.postMessage({ t: 'init', wasm: url(wasm) });
    const [fw, ...songs] = await Promise.all([get(firmware).then(tick), ...list.map(([t, dir]) => get(MUSIC[t] ?? PODCASTS[t]).then((data) => tick({ path: `${dir}/${t}.mp3`, data })))]);
    this.original = this.fw = readFirmware('firmware.bin', fw); this.songs = songs; await ready; tick(); this.boot();
  }
  boot() { this.blank(); this.next = 0; const l = new TextEncoder().encode('#EXTM3U\r\n' + this.songs.filter((s) => s.path.startsWith('Music/')).map((s) => '../' + s.path).join('\r\n') + '\r\n'); this.worker.postMessage({ t: 'start', fw: this.fw, files: [...this.songs, { path: 'Playlists/Demo.m3u', data: l }] }); this.log(`Power on: ${this.name}`); }
  use(name, bytes) { this.fw = readFirmware(name, bytes); this.name = name; this.boot(); }
  add(name, data) { const clean = name.replace(/[\\/:*?"<>|]/g, '_'); this.songs = this.songs.filter((s) => s.path !== `Music/${clean}`); this.songs.push({ path: `Music/${clean}`, data }); }
  on(d) {
    if (d.t === 'ink') { this.draw(d.px); if (d.flash) this.log('Screen: clean refresh'); } else if (d.t === 'audio') this.play(d.f, d.rate); else if (d.t === 'log') this.log(d.text); else if (d.t === 'stat') { this.stat = d; this.dispatchEvent(new Event('stat')); } else if (d.t === 'ready') this.ok();
  }
  press(b, on) { this.worker?.postMessage({ t: 'btn', b, on }); } headphones(on) { this.worker?.postMessage({ t: 'hp', on }); } card(on) { this.worker?.postMessage({ t: 'card', on }); } run(on) { this.worker?.postMessage({ t: 'run', on }); }
  async sound(on) { if (on && !this.audio) { this.audio = new AudioContext(); this.gain = this.audio.createGain(); this.gain.connect(this.audio.destination); } this.hearing = on; if (this.audio) await (on ? this.audio.resume() : this.audio.suspend()); this.dispatchEvent(new Event('sound')); }
  play(f, rate) {
    const a = this.audio; if (!this.hearing || a?.state !== 'running' || !rate) return; const n = f.length / 2, b = a.createBuffer(2, n, rate), l = b.getChannelData(0), r = b.getChannelData(1); for (let i = 0; i < n; i++) { l[i] = f[2 * i]; r[i] = f[2 * i + 1]; }
    this.gain.gain.value = this.stat.vol === 255 ? 0 : 10 ** (.65 * (this.stat.vol ?? 60) * .5 / 20);       // same gentler volume curve as the rest of the site
    if (this.next < a.currentTime + .02) this.next = a.currentTime + .16; if (this.next > a.currentTime + .8) return; const s = a.createBufferSource(); s.buffer = b; s.connect(this.gain); s.start(this.next); this.next += n / rate;
  }
}
