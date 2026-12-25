// Runs the emulated board in its own thread: firmware in, ink and sound out.
import create from '../public/chip.js';
let m, buf, on = false, clock = 0, wall = 0, busy = 0, seen = -1, statAt = 0, slow = 0;
const put = (d) => { const p = m._malloc(d.length); m.HEAPU8.set(d, p); return p; };
function start({ fw, files }) {
  m._chip_erase(); for (const [at, d] of fw) { const p = put(d); m._chip_load(at, p, d.length); m._free(p); }
  let mb = 64; for (const f of files) mb += Math.ceil(f.data.length / 1048576) + 1; m.ccall('fat_format', null, ['number', 'string'], [Math.min(mb, 480), 'PAPERMP3']);
  for (const f of files) { const p = put(f.data); if (!m.ccall('fat_add', 'number', ['string', 'number', 'number'], [f.path, p, f.data.length])) postMessage({ t: 'log', text: `The card is full: ${f.path}` }); m._free(p); }
  m._chip_card(1); m._chip_headphones(1); m._chip_power_on(); m._chip_log_take(); clock = 0; wall = performance.now(); on = true;
}
function step() {
  const now = performance.now(), behind = now - wall - clock; if (behind > 400) { slow += behind - 100; wall += behind - 100; }      // too slow: let time slip instead of falling further behind
  const until = now + 12, t0 = now; while (on && now - wall > clock && performance.now() < until) { m._chip_run(4000); clock += 4; sound(); } busy += performance.now() - t0;
  const e = m._chip_ink_event(); if (e) { const p = m._chip_ink() >> 2, f = m.HEAPF32, px = new Uint8Array(40000); for (let i = 0; i < 40000; i++) px[i] = f[p + i] * 255; postMessage({ t: 'ink', px, flash: !!(e & 2) }, [px.buffer]); }
  const log = m.UTF8ToString(m._chip_log_take()); if (log) for (const l of log.trim().split('\n')) postMessage({ t: 'log', text: l });
  if (now - statAt > 250) { const s = (k) => m._chip_stat(k) >>> 0, el = now - statAt; postMessage({ t: 'stat', mhz: s(0) / 1e6, scans: s(1), full: s(2), read: s(3), written: s(4), stopped: s(5), asleep: s(6), dac: s(10), vol: s(11), load: busy / el, slip: slow / el }); busy = slow = 0; statAt = now; }
}
function sound() { const n = m._chip_audio(buf, 4096); if (!n) return; const f = m.HEAPF32.slice(buf >> 2, (buf >> 2) + 2 * n); postMessage({ t: 'audio', f, rate: m._chip_audio_rate() }, [f.buffer]); }
onmessage = async ({ data: d }) => {
  if (d.t === 'init') { m = await create({ locateFile: () => d.wasm }); buf = m._malloc(4096 * 8); setInterval(() => { if (on) step(); }, 8); postMessage({ t: 'ready' }); }
  else if (d.t === 'start') start(d); else if (d.t === 'btn') m._chip_button(d.b, d.on ? 1 : 0); else if (d.t === 'hp') m._chip_headphones(d.on ? 1 : 0); else if (d.t === 'card') m._chip_card(d.on ? 1 : 0);
  else if (d.t === 'run') { on = d.on; wall = performance.now() - clock; }
};
