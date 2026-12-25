import './style.css';
import config from '../site.config.json';
import { Player, BTN } from './player.js';
import { Device, PARTS } from './device.js';
import { Board, LINKS, CHIPS, PADS, describe, wires, netName, nets } from './board.js';
import { Chip } from './chip.js';
import { tune, saved } from './tune.js';
import parts from '../../Documentation/Images/parts-laid-out.jpg';
import shell from '../../Documentation/Images/shell-with-buttons.jpg';
import half from '../../Documentation/Images/back-with-battery.jpg';
import hand from '../../Documentation/Images/player-in-hand.jpg';

const $ = (id) => document.getElementById(id), all = (q) => [...document.querySelectorAll(q)], calm = matchMedia('(prefers-reduced-motion: reduce)').matches;
const tuning = PREVIEW || location.hash === '#tune', defaults = structuredClone(config); if (tuning) saved(config);
[['i-parts', parts], ['i-shell', shell], ['i-half', half], ['i-hand', hand]].forEach(([i, s]) => { $(i).src = s; });

const player = new Player(), device = new Device($('stage'), config);
function look() {
  const c = config.colours, r = document.documentElement.style; r.setProperty('--paper', c.paper); r.setProperty('--board', c.board); r.setProperty('--accent', c.accent);
  for (const e of all('[data-t]')) if (config.text[e.dataset.t]) e.textContent = config.text[e.dataset.t];
  if (device.parts.shell) device.style();
}
look();

// ---- buttons: on the model, on the page and on the keyboard
const down = new Set();
let view = 'home'; const chip = new Chip();
function press(b, on) { if (on === down.has(b)) return; on ? down.add(b) : down.delete(b); (view === 'sandbox' ? chip : player).press(b, on); device.show(b, on); all(`[data-btn="${b}"]`).forEach((e) => e.classList.toggle('on', on)); }
device.onpress = press;
for (const e of all('[data-btn]')) {
  const b = +e.dataset.btn; e.addEventListener('pointerdown', (v) => { e.setPointerCapture(v.pointerId); press(b, true); });
  for (const n of ['pointerup', 'pointercancel', 'lostpointercapture']) e.addEventListener(n, () => press(b, false));
  e.addEventListener('keydown', (v) => { if (v.key === ' ' || v.key === 'Enter') { v.preventDefault(); press(b, true); } }); e.addEventListener('keyup', () => press(b, false)); e.addEventListener('blur', () => press(b, false));
}
const KEYS = { Enter: BTN.play, ' ': BTN.play, ArrowDown: BTN.skip, ArrowRight: BTN.skip, ArrowUp: BTN.back, ArrowLeft: BTN.back, '+': BTN.up, '=': BTN.up, '-': BTN.down };
$('stage').addEventListener('keydown', (e) => { if (e.key in KEYS && !e.ctrlKey && !e.metaKey) { e.preventDefault(); press(KEYS[e.key], true); } });
$('stage').addEventListener('keyup', (e) => { if (e.key in KEYS) press(KEYS[e.key], false); });
$('stage').addEventListener('blur', () => [...down].forEach((b) => press(b, false))); addEventListener('blur', () => [...down].forEach((b) => press(b, false)));

// ---- sound
const source = () => (view === 'sandbox' ? chip : player), talk = () => { const on = !!source().hearing; $('sound-toggle').setAttribute('aria-pressed', on); $('sound-toggle').textContent = on ? 'Sound is on' : 'Turn sound on'; };
player.addEventListener('sound', talk); chip.addEventListener('sound', talk); $('sound-toggle').onclick = () => source().sound(!source().hearing);
const HZ = [31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000];
$('bands').innerHTML = HZ.map((f, i) => `<label><input type="range" min="-12" max="12" step="1" value="0" data-band="${i}" aria-label="${f < 1000 ? f + ' hertz' : f / 1000 + ' kilohertz'}">${f < 1000 ? f : f / 1000 + 'k'}</label>`).join('');
$('bands').oninput = (e) => { player.eq(+e.target.dataset.band, +e.target.value); };
$('preset').onchange = (e) => player.preset(+e.target.value);
$('eq-play').onclick = async () => {
  const s = player.state, silent = !player.hearing; await player.sound(true);
  if (s.playing) { if (!silent) press1(BTN.play); } else if (s.paused) press1(BTN.play); else { player.m._emu_send_event(BTN.play, 2); }
};
function press1(b) { player.m._emu_send_event(b, 1); }
function curve() {                                       // response of the ten peaking filters, over the live spectrum
  const c = $('curve'), w = c.clientWidth, h = c.clientHeight, d = Math.min(devicePixelRatio, 2); if (c.width !== Math.round(w * d)) { c.width = w * d; c.height = h * d; }
  const g = c.getContext('2d'), st = getComputedStyle(document.body), x = (f) => w * (Math.log2(f / 31) + .5) / 10, y = (db) => 127 - db * 8.45; g.setTransform(d, 0, 0, d, 0, 0); g.clearRect(0, 0, w, h);
  if (player.hearing && player.analyser) {
    const a = curve.a ??= new Float32Array(player.analyser.frequencyBinCount); player.analyser.getFloatFrequencyData(a); g.fillStyle = st.getPropertyValue('--accent'); g.globalAlpha = .5;
    for (let i = 0; i < 80; i++) { const f0 = 31 * 2 ** (i / 8 - .5), f1 = f0 * 2 ** .125; let m = -120; for (let k = Math.max(1, Math.floor(f0 / 11.72)); k <= Math.ceil(f1 / 11.72); k++) m = Math.max(m, a[k]); const v = Math.max(0, (m + 92) / 72) * (h - 34); g.fillRect(x(f0) + 1, h - 30 - v, x(f1) - x(f0) - 2, v); }
    g.globalAlpha = 1;
  }
  g.strokeStyle = st.color; g.globalAlpha = .25; g.beginPath(); g.moveTo(0, y(0)); g.lineTo(w, y(0)); g.stroke(); g.globalAlpha = 1; g.lineWidth = 3; g.beginPath();
  for (let i = 0; i <= w; i += 3) {
    const f = 31 * 2 ** (i / w * 10 - .5), fs = 48000, W = 2 * Math.PI * f / fs; let db = 0;
    if (player.state.eqPreset) HZ.forEach((f0, k) => { const G = player.state.eqGains[k]; if (!G) return; const A = 10 ** (G / 40), w0 = 2 * Math.PI * f0 / fs, al = Math.sin(w0) / 2.82, co = Math.cos(w0), m = (b0, b1, b2) => { const re = b0 + b1 * Math.cos(W) + b2 * Math.cos(2 * W), im = b1 * Math.sin(W) + b2 * Math.sin(2 * W); return re * re + im * im; }; db += 10 * Math.log10(m(1 + al * A, -2 * co, 1 - al * A) / m(1 + al / A, -2 * co, 1 - al / A)); });
    i ? g.lineTo(i, y(db)) : g.moveTo(i, y(db));
  }
  g.stroke(); g.lineWidth = 1;
}

// ---- taking apart
const slider = $('explode'); let touched = false;
const slide = (v) => { slider.value = v * 1000; slider.style.setProperty('--v', `${v * 100}%`); };
slider.oninput = () => { touched = true; device.slow = 90; slide(slider.value / 1000); };
$('chips').innerHTML = PARTS.map(([id, n]) => `<button data-part="${id}" aria-pressed="false">${n}</button>`).join('');
$('tags').innerHTML = PARTS.map(([id, n]) => `<button data-part="${id}" aria-pressed="false">${n}</button>`).join(''); $('lines').innerHTML = PARTS.map(() => '<path/>').join('');
$('chips').onclick = $('tags').onclick = (e) => {
  const id = e.target.dataset.part; if (!id) return; const on = device.selected === id ? null : id; device.select(on); if (on && slider.value < 900) { device.slow = 420; slide(1); touched = true; }
  all('[data-part]').forEach((b) => b.setAttribute('aria-pressed', b.dataset.part === on)); $('part').textContent = on ? PARTS.find((p) => p[0] === on)[2] : ''; $('more').hidden = on !== 'pcb';
};
function labels() {
  const on = device.shot === 'apart' && device.apart > .82 && device.w > 960, tags = $('tags').children, paths = $('lines').children; $('tags').style.opacity = $('lines').style.opacity = on ? Math.min(1, (device.apart - .82) / .14) : 0; $('tags').style.visibility = on ? 'visible' : 'hidden'; if (!on) return;
  const pts = PARTS.map(([id], i) => ({ i, id, p: device.place(id) })), mid = device.w / 2, x0 = Math.max(170, device.w * .13), x1 = device.w - x0; pts.sort((a, b) => a.p[0] - b.p[0]);
  const half = Math.ceil(pts.length / 2), box = document.querySelector('#apart .top').getBoundingClientRect(), dock = document.querySelector('.dock').getBoundingClientRect(), top = Math.max(box.bottom + 40, 90), bot = Math.max(top + 200, dock.top - 30);
  [pts.slice(0, half), pts.slice(half)].forEach((g, right) => {
    g.sort((a, b) => a.p[1] - b.p[1]); const gap = (bot - top) / Math.max(1, g.length - 1);
    g.forEach((q, k) => { const y = top + gap * k, x = right ? x1 : x0, e = tags[q.i], dim = device.selected && device.selected !== q.id; e.style.transform = `translate(${x}px, ${y}px) translate(${right ? '8px' : 'calc(-100% - 8px)'}, -50%)`; e.style.opacity = paths[q.i].style.opacity = dim ? .25 : 1; paths[q.i].setAttribute('d', `M${x} ${y}L${x + (right ? -26 : 26)} ${y}L${q.p[0]} ${q.p[1]}`); });
  });
}

// ---- bench
const mirror = $('mirror').getContext('2d'); mirror.imageSmoothingEnabled = false;
$('hp').onclick = () => { const v = !player.state.hpIn; player.headphones(v); player.log(v ? 'Headphones plugged in' : 'Headphones pulled out'); };
$('usb').onclick = (e) => { const v = e.currentTarget.getAttribute('aria-pressed') !== 'true'; e.currentTarget.setAttribute('aria-pressed', v); player.usb(v); player.log(v ? 'USB cable connected' : 'USB cable removed'); };
all('[data-scene]').forEach((b) => { b.onclick = () => { player.scene(+b.dataset.scene); player.log(b.textContent); if (b.dataset.scene === '3') $('usb').setAttribute('aria-pressed', false); }; });
$('shut').onclick = (e) => { const shut = device.wantOpen > 0; device.wantOpen = shut ? 0 : 1; e.target.textContent = shut ? 'Open the back' : 'Close the back'; e.target.setAttribute('aria-pressed', !shut); };
$('shot-save').onclick = () => { const c = Object.assign(document.createElement('canvas'), { width: 400, height: 400 }), g = c.getContext('2d'); g.imageSmoothingEnabled = false; g.drawImage(player.canvas, 0, 0, 400, 400); Object.assign(document.createElement('a'), { download: 'papermp3-screen.png', href: c.toDataURL() }).click(); };
if (self !== top) $('shot-save').hidden = true;             // an embedding page can block downloads
const mmss = (ms) => { const s = Math.floor(ms / 1000), h = Math.floor(s / 3600); return (h ? h + ':' : '') + String(Math.floor(s / 60) % 60).padStart(h ? 2 : 1, '0') + ':' + String(s % 60).padStart(2, '0'); };
let old = '';
function status() {
  const s = player.state = player.read(), idle = !s.playing && !s.paused;
  const rows = [['Playback', idle ? 'Stopped' : s.playing ? 'Playing' : 'Paused'], ['Track', idle ? 'None' : s.artist ? `${s.title}, ${s.artist}` : s.title], ['Position', idle ? 'None' : `${mmss(s.posMs)} of ${mmss(s.lenMs)}`], ['Format', idle ? 'None' : s.format], ['Path', idle ? 'None' : s.bitPerfect ? 'Bit-perfect' : 'Processed'], ['EQ', s.eqActive ? `${s.eqPresetName}, ${(s.eqPreampTenths / 10).toFixed(1)} dB headroom` : 'Off'], ['Volume', `${s.volStep} of 16`], ['Refreshes', `${s.fullRefreshes} full, ${s.partialRefreshes} fast`]];
  const now = JSON.stringify(rows); if (now !== old) { old = now; $('state').replaceChildren(...rows.flatMap(([a, b]) => [Object.assign(document.createElement('dt'), { textContent: a }), Object.assign(document.createElement('dd'), { textContent: b, title: b })])); }
  $('hp').setAttribute('aria-pressed', s.hpIn); $('hp').textContent = s.hpIn ? 'Headphones in' : 'Headphones out'; $('eq-play').textContent = s.playing && player.hearing ? 'Pause music' : 'Play music';
  if (document.activeElement?.dataset?.band === undefined || !$('bands').matches(':active')) all('[data-band]').forEach((e, i) => { const v = s.eqPreset ? s.eqGains[i] : 0; if (+e.value !== v) e.value = v; });
  if ($('preset').value !== String(s.eqPreset)) $('preset').value = s.eqPreset;
  $('eq-note').textContent = s.eqActive ? `To leave room for the boosts, the volume is ${(-s.eqPreampTenths / 10).toFixed(1)} dB lower.` : 'With the EQ off, the music passes through untouched.';
}

// ---- log lists
function logTo(target, list, copy) {
  const keep = [], t = performance.now(); $(copy).onclick = async (e) => { try { await navigator.clipboard.writeText(keep.join('\n')); e.target.textContent = 'Copied'; } catch { e.target.textContent = 'Not allowed'; } setTimeout(() => { e.target.textContent = 'Copy'; }, 1500); };
  target.addEventListener('log', (e) => { const n = ((performance.now() - t) / 1000).toFixed(1) + ' s', li = document.createElement('li'), ol = $(list), end = ol.scrollTop + 160 > ol.scrollHeight; li.append(Object.assign(document.createElement('time'), { textContent: n }), e.detail); ol.append(li); keep.push(`${n}\t${e.detail}`); if (ol.children.length > 200) ol.firstChild.remove(); if (end) ol.scrollTop = 1e6; });
}
logTo(player, 'log', 'copy-log'); logTo(chip, 'sb-log', 'sb-copy');

// ---- sandbox
let boxed;
async function enterSandbox() {
  if (boxed) { chip.run(true); return; } boxed = true; const say = (t, bad) => { $('sb-state').textContent = t; $('sb-state').classList.toggle('bad', !!bad); };
  try { await chip.start((v) => say(`Loading the firmware and a few songs: ${Math.round(v * 100)}%`)); say('Starting up'); if (view !== 'sandbox') chip.run(false); } catch (e) { console.error(e); boxed = false; say(`The sandbox didn't start: ${e.message}`, true); return; }
  chip.addEventListener('stat', () => {
    const s = chip.stat; say(s.stopped ? 'The firmware crashed. Restart it, or load another file.' : s.slip > .25 ? `Running at ${Math.round((1 - s.slip) * 100)}% of full speed on this computer` : 'Running', s.stopped);
    const rows = [['Processor', s.asleep ? 'Asleep until the next key press' : `${s.mhz} MHz`], ['Screen updates', `${s.scans.toLocaleString('en')}, ${s.full} clean`], ['Card', `${(s.read / 2048).toFixed(1)} MB read, ${(s.written / 2).toFixed(0)} KB written`], ['DAC', s.dac ? `On, ${(-s.vol / 2).toFixed(1)} dB` : 'Off']];
    $('sb-stat').replaceChildren(...rows.flatMap(([a, b]) => [Object.assign(document.createElement('dt'), { textContent: a }), Object.assign(document.createElement('dd'), { textContent: b })]));
  });
  $('fw-file').onchange = async (e) => { const f = e.target.files[0]; if (!f) return; try { chip.use(f.name, new Uint8Array(await f.arrayBuffer())); $('sb-fw').textContent = f.name; $('sb-fw').classList.remove('bad'); $('fw-orig').hidden = false; } catch (x) { $('sb-fw').textContent = x.message; $('sb-fw').classList.add('bad'); } e.target.value = ''; };
  $('fw-orig').onclick = (e) => { chip.fw = chip.original; chip.name = $('sb-fw').textContent = 'PaperMP3 3.1.0'; $('sb-fw').classList.remove('bad'); e.target.hidden = true; chip.boot(); }; $('sb-restart').onclick = () => chip.boot();
  $('song-file').onchange = async (e) => { for (const f of e.target.files) { if (f.size > 2e8) { chip.log(`${f.name} is too big for the emulated card`); continue; } chip.add(f.name, new Uint8Array(await f.arrayBuffer())); chip.log(`Copied ${f.name} to the card`); } e.target.value = ''; chip.boot(); };
  const flip = (id, on, off, act) => { $(id).onclick = (e) => { const v = e.target.getAttribute('aria-pressed') !== 'true'; e.target.setAttribute('aria-pressed', v); e.target.textContent = v ? on : off; act(v); chip.log(v ? on : off); }; }; flip('sb-hp', 'Headphones in', 'Headphones out', (v) => chip.headphones(v)); flip('sb-card', 'Card in', 'Card out', (v) => chip.card(v));
}

// ---- board
let board, boardLink = null, boardRef = null; const boxes = [['PMIC', 20, 20, 'Power chip'], ['USB', 150, 20, 'USB-C'], ['SDCARD', 280, 20, 'Card'], ['MCU', 130, 140, 'Processor', 140], ['EINK', 280, 260, 'Display'], ['AMP', 20, 260, 'DAC'], ['3.5mm', 20, 140, 'Headphones'], ['SW1', 150, 260, 'Buttons'], ['X1', 280, 140, 'Crystal']];
const roads = [['Control', 'M200 160L70 40'], ['USB', 'M200 40L200 160'], ['Memory card', 'M330 40L215 160'], ['Display', 'M330 280L215 160'], ['Audio data', 'M70 280L185 160'], ['Headphones', 'M70 280L70 160'], ['Buttons', 'M200 280L200 160'], ['Audio data', 'M330 160L330 212L100 212L85 262'], ['USB', 'M165 40L100 40']];
function link(name) {
  boardLink = name; boardRef = null; const l = LINKS.find((x) => x[0] === name); $('board-home').hidden = false; $('board-part').hidden = true;
  document.querySelectorAll('#links button').forEach((b) => b.setAttribute('aria-pressed', b.dataset.link === name)); document.querySelectorAll('#map path').forEach((p) => p.classList.toggle('on', p.dataset.link === name)); $('map').classList.toggle('lit', !!name);
  if (!l) { $('link-text').textContent = 'Pick a connection to see its copper.'; board.light(null, null); return; }
  const refs = [...new Set(l[2].flatMap((n) => (nets[n] ?? []).map((x) => x[0])))]; $('link-text').textContent = l[3]; board.light(refs, l[2], l[1]);
}
function part(ref) {
  if (!ref) return link(null); boardRef = ref; boardLink = null; const [title, no, text] = describe(ref), w = wires(ref), sig = w.filter((x) => x.net !== 'AGND' && x.to.length < 9);
  $('board-home').hidden = true; $('board-part').hidden = false; $('bp-title').textContent = title; $('bp-meta').textContent = [ref, no].filter(Boolean).join(', '); $('bp-text').textContent = text;
  const btn = (t, f) => Object.assign(document.createElement('button'), { type: 'button', textContent: t, onclick: f });
  $('bp-wires').replaceChildren(...w.map((x) => { const li = document.createElement('li'), sp = document.createElement('span'), show = x.to.slice().sort((a, b) => !!CHIPS[b]?.[0] - !!CHIPS[a]?.[0]).slice(0, 8); sp.append(...show.map((r) => btn(CHIPS[r]?.[0] || PADS[r] || r, () => part(r)))); if (x.to.length > 8) sp.append(` and ${x.to.length - 8} more`); if (!x.to.length) sp.append('Nothing else'); const b = btn(netName(x.net), () => board.light([ref, ...x.to], [x.net])); b.title = `Pin ${x.pins.join(', ')}`; li.append(b, sp); return li; }));
  board.light([ref, ...new Set(sig.flatMap((x) => x.to))], sig.map((x) => x.net)); scrollTo(0, innerWidth <= 760 ? scrollY : 0);
}
async function enterBoard() {
  if (!board) {
    board = new Board(device); $('links').innerHTML = LINKS.map(([n, c]) => `<button data-link="${n}" aria-pressed="false" style="--c:${c}"><i></i>${n}</button>`).join(''); $('links').onclick = (e) => { const n = e.target.closest('button')?.dataset.link; if (n) link(boardLink === n ? null : n); };
    $('map').innerHTML = roads.map(([n, d]) => `<path data-link="${n}" d="${d}" stroke="${LINKS.find((l) => l[0] === n)[1]}"/>`).join('') + boxes.map(([r, x, y, t, w = 100]) => `<g tabindex="0" role="button" data-ref="${r}"><rect x="${x}" y="${y}" width="${w}" height="42" rx="7"/><text x="${x + w / 2}" y="${y + 26}">${t}</text></g>`).join('');
    $('map').onclick = (e) => { const r = e.target.closest('g')?.dataset.ref; if (r) part(r); }; $('map').onkeydown = (e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); $('map').onclick(e); } };
    $('board-all').onclick = () => link(null); $('flip').onclick = (e) => { board.side ^= 1; board.turned = !board.side; device.config.shots.board.turn = board.side ? 180 : 0; device.home(); e.target.textContent = board.side ? 'Show the front' : 'Show the back'; };
    $('names').onclick = (e) => { board.all = !board.all; e.target.setAttribute('aria-pressed', board.all); $('names-layer').classList.toggle('all', board.all); device.dirty = 2; }; for (const [id, k] of [['zoom-in', .8], ['zoom-out', 1.25]]) $(id).onclick = () => { device.zoom = Math.min(1.6, Math.max(.3, device.zoom * k)); device.dirty = 3; };
    $('names-layer').onclick = (e) => { const r = e.target.dataset.ref; if (r) part(r); }; $('link-text').textContent = 'Loading the board';
    try { await board.load(() => {}); } catch (e) { $('link-text').textContent = 'The board model did not load.'; console.error(e); board = null; return; }
  }
  if (view !== 'board') return; board.show(true); link(null);
}
device.ontap = (at) => { if (view === 'board' && board?.boxes) part(board.pick(at)); }; device.onhover = (at) => board?.boxes && board.pick(at);
function nameTags() {
  const layer = $('names-layer'), want = board.labels(), have = layer.children; while (have.length < want.length) layer.append(document.createElement('button')); const edge = innerWidth > 760 ? innerWidth - document.querySelector('#view-board .side').offsetWidth : innerWidth, low = innerWidth > 760 ? innerHeight : innerHeight * .62 - scrollY - 60;
  if (!board.all) { const put = []; for (const w of want.sort((a, b) => a[3] - b[3])) { const hw = w[1].length * 3.9 + 8; for (let k = 0; k < 4; k++) { const hit = put.find((q) => Math.abs(q[2] - w[2]) < q[4] + hw && Math.abs(q[3] - w[3]) < 21); if (!hit) break; w[3] = hit[3] + 21; } w[4] = hw; put.push(w); } }
  else { const put = []; for (const w of want.sort((a, b) => !!CHIPS[b[0]]?.[0] - !!CHIPS[a[0]]?.[0])) { const hw = w[1].length * 3.6 + 3; if (put.some((q) => Math.abs(q[2] - w[2]) < q[4] + hw && Math.abs(q[3] - w[3]) < 15)) w[2] = 1e5; else { w[4] = hw; put.push(w); } } }
  for (let i = 0; i < have.length; i++) { const e = have[i], w = want[i]; e.hidden = !w || w[2] > edge - 6 || w[3] > low; if (!w) continue; if (e.dataset.ref !== w[0] || e.textContent !== w[1]) { e.dataset.ref = w[0]; e.textContent = w[1]; } e.style.transform = `translate(${w[2].toFixed(1)}px, ${w[3].toFixed(1)}px) translate(-50%, -50%)`; }
}

// ---- which page and section is on screen
const secs = all('main > section'), VIEWS = { '#board': 'board', '#sandbox': 'sandbox' }; let panel, keepY = 0;
function route() {
  const next = VIEWS[location.hash] ?? 'home'; if (next !== view) {
    [...down].forEach((b) => press(b, false)); if (view === 'home') keepY = scrollY; if (view === 'board') { board?.show(false); device.zoom = 1; } if (view === 'sandbox') { chip.sound(false); chip.run(false); }
    view = next; if (view === 'home') delete document.body.dataset.view; else document.body.dataset.view = view; $('top').classList.toggle('solid', view !== 'home'); $('top').classList.remove('up'); $('view-board').hidden = view !== 'board'; $('view-sandbox').hidden = view !== 'sandbox'; device.canzoom = view === 'board';
    if (view === 'home') scrollTo({ top: keepY, behavior: 'instant' }); else { scrollTo({ top: 0, behavior: 'instant' }); player.sound(false); }
    if (view === 'home' && location.hash) document.querySelector(location.hash)?.scrollIntoView({ behavior: 'instant' });
    if (device.screen) { device.screen.image = view === 'sandbox' ? chip.canvas : player.canvas; device.screen.needsUpdate = true; } if (view === 'sandbox') enterSandbox(); if (view === 'board' && device.parts.shell) enterBoard(); talk();
  } where();
}
addEventListener('hashchange', route);
function room() {
  const t = document.querySelector('#apart .top'), d = document.querySelector('.dock'); if (!d.offsetHeight) return; device.room = { top: t.offsetTop + t.offsetHeight + 12, bottom: d.offsetTop - 6, width: innerWidth > 960 ? innerWidth - 360 : innerWidth - 24 }; device.dirty = 3;
}
addEventListener('resize', room); document.fonts?.ready.then(room); room();
function where() {
  const m = innerHeight * .5, s = view !== 'home' ? view : secs.find((e) => { const b = e.getBoundingClientRect(); return b.top <= m && b.bottom > m; })?.id ?? 'hero'; if (document.body.dataset.shot === s) return; document.body.dataset.shot = s;
  if (s !== 'build') device.aim(s); if (s !== 'apart' && device.selected) $('tags').querySelector('[aria-pressed=true]')?.click();
  if (s === 'apart' && !touched) { device.slow = 900; slide(1); } if (s !== 'apart') device.slow = 260;
  device.wantOpen = s === 'numbers' && $('shut').getAttribute('aria-pressed') === 'true' ? 1 : 0; panel?.draw();
}
let lastY = scrollY;
addEventListener('scroll', () => { where(); const y = scrollY, h = $('top'); if (Math.abs(y - lastY) > 6) { h.classList.toggle('up', y > lastY && y > 60); lastY = y; } h.classList.toggle('solid', y > 8 || view !== 'home'); if (view === 'board') device.dirty = 2; }, { passive: true });

// ---- run
let last = performance.now(), slow = 0, visible = true, intro = 0;
document.addEventListener('visibilitychange', () => { visible = !document.hidden; last = performance.now(); });
function loop(t) {
  requestAnimationFrame(loop); const dt = Math.min(200, t - last); last = t; if (!visible) return; const s = document.body.dataset.shot;
  if (view === 'sandbox') { if (chip.changed && device.screen) { chip.changed = false; device.screen.needsUpdate = true; device.dirty = 2; } }
  else if (player.tick(dt) && device.screen) { device.screen.needsUpdate = true; device.dirty = 2; if (s === 'bench') mirror.drawImage(player.canvas, 0, 0, 400, 400); }
  if ((slow += dt) > 120) { slow = 0; status(); if (s === 'bench') mirror.drawImage(player.canvas, 0, 0, 400, 400); }
  if (s === 'sound') curve();
  device.want = intro > 0 ? 0 : s === 'apart' ? slider.value / 1000 : 0; intro -= dt;
  if (s !== 'build' && device.frame(dt)) { if (s === 'board') { if (board?.boxes) nameTags(); } else labels(); }
}
$('sound-toggle').disabled = $('eq-play').disabled = true;
await player.start(); $('preset').innerHTML = player.presets().map((n, i) => `<option value="${i}">${n}</option>`).join(''); $('sound-toggle').disabled = $('eq-play').disabled = false;
requestAnimationFrame(loop); route();
try {
  await device.load(player.canvas, (p) => { $('bar').style.transform = `scaleX(${p})`; });
  $('wait').hidden = true; look(); if (view === 'board') enterBoard(); if (view === 'sandbox') { device.screen.image = chip.canvas; device.screen.needsUpdate = true; } if (!calm && scrollY < innerHeight / 2) { device.apart = 1; device.slow = 520; device.spin.y = -100; device.spin.home = true; }
} catch (e) { $('wait-text').textContent = 'The 3D model did not load. The buttons and the bench still work.'; console.error(e); }
if (tuning) panel = tune(config, defaults, device, look, () => (document.body.dataset.shot === 'build' ? 'numbers' : document.body.dataset.shot));
window.papermp3 = { player, device, chip, get board() { return board; } };
