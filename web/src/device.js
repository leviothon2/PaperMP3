// The 3D stage: the V2 assembly, its buttons, its screen and how it comes apart.
import * as THREE from 'three';
import { GLTFLoader } from 'three/examples/jsm/loaders/GLTFLoader.js';
import { MeshoptDecoder } from 'three/examples/jsm/libs/meshopt_decoder.module.js';
import glb from '../public/papermp3.glb';
import { BTN } from './player.js';

const V = (x, y, z) => new THREE.Vector3(x, y, z), D = Math.PI / 180, ease = (t) => t * t * (3 - 2 * t), clamp = (v, a = 0, b = 1) => Math.min(b, Math.max(a, v));
// where each part goes (mm) and when, on a slider from 0 to 1; more than one stop = a path
const APART = {
  cover: [[0, .22], [0, 0, -92]], magnets_cover: [[.12, .3], [0, 0, -80]],
  battery: [[.14, .36], [0, 0, -66]], sd: [[.26, .5], [15, 0, 0], [24, 0, -48]],
  screws_back: [[.3, .5], [0, 0, -54]], screws_left: [[.36, .52], [-22, 0, 0]], screws_right: [[.36, .52], [22, 0, 0]], screws_top: [[.36, .52], [0, 13, 0]],
  magnets_subframe: [[.46, .66], [0, 0, -44]], subframe: [[.48, .7], [0, 0, -32]], inserts_sub: [[.56, .76], [0, 0, -32]], interposer: [[.52, .74], [0, -16, -32]],
  screws_pcb: [[.62, .78], [0, 0, -13]], standoffs: [[.62, .78], [0, 0, -15]],
  shell: [[.64, 1], [0, 0, 62]], inserts: [[.72, 1], [0, 0, 50]], btn_left: [[.68, 1], [0, 0, 40]], btn_center: [[.68, 1], [0, 0, 40]], btn_right: [[.68, 1], [0, 0, 40]],
  vol_up: [[.66, .98], [9, 0, 40]], vol_down: [[.66, .98], [9, 0, 40]], display: [[.74, 1], [0, 0, 20]],
};
export const PARTS = [
  ['shell', 'Shell', '3D printed. The edges are G3 curves, so reflections run across them without a kink.'],
  ['btn_center', 'Buttons', 'Back, play and skip. They press three tactile switches on the board.', ['btn_left', 'btn_right']],
  ['vol_up', 'Volume buttons', 'Taken from an iPhone 4 volume rocker. Estimated here from photos.', ['vol_down']],
  ['inserts', 'Heat-set inserts', 'Eight M2 brass inserts, melted into the shell and subframe.', ['inserts_sub']],
  ['display', 'Display', '1.54 inch e-paper, 200 × 200. Its ribbon folds through a slot in the board.'],
  ['pcb', 'Mainboard V2', 'STM32U575 processor, CS43131 DAC and nPM1300 power chip on four layers, 40 × 65 mm.'],
  ['standoffs', 'Standoffs', 'Two 5 mm brass standoffs join the board to the subframe.', ['screws_pcb']],
  ['subframe', 'Subframe', 'Holds the battery and leaves a window to the microSD card.'],
  ['interposer', 'Battery board', 'Spring pins on both sides, so the battery needs no wires.'],
  ['sd', 'microSD card', 'Holds music, podcasts, playlists and settings.'],
  ['battery', 'Battery', 'Sony NP-BJ1 or Nikon EN-EL19 camera battery. Lifts out without tools.'],
  ['screws_back', 'Screws', 'Ten M2 screws in total. Four of them also hold the back cover, because magnets grip steel.', ['screws_left', 'screws_right', 'screws_top']],
  ['magnets_cover', 'Magnets', 'Ten 5 × 1 mm magnets: seven in the cover and three in the subframe.', ['magnets_subframe']],
  ['cover', 'Back cover', 'Snaps on with magnets. No screws.'],
];
const PRESS = { btn_left: BTN.back, btn_center: BTN.play, btn_right: BTN.skip, vol_up: BTN.up, vol_down: BTN.down };
const TRAVEL = { btn_left: V(0, 0, -.55), btn_center: V(0, 0, -.55), btn_right: V(0, 0, -.55), vol_up: V(-.45, 0, 0), vol_down: V(-.45, 0, 0) };

function studio(renderer) {                               // softboxes: long lights that show how the edges curve
  const s = new THREE.Scene(); s.background = new THREE.Color('#5b5d61');
  const panel = (w, h, p, k, c = '#ffffff') => { const m = new THREE.Mesh(new THREE.PlaneGeometry(w, h), new THREE.MeshBasicMaterial({ color: new THREE.Color(c).multiplyScalar(k), side: 2 })); m.position.set(...p); m.lookAt(0, 0, 0); s.add(m); };
  panel(9, 3, [0, 9, 3], 9); panel(1.1, 12, [-9, 1, 4], 11); panel(1.6, 10, [9, 0, 2], 7, '#fff3e2'); panel(8, 1, [0, -3, 10], 2.2); panel(10, 5, [0, 2, -10], 3, '#dfe9ff'); panel(16, 16, [0, -10, 0], .35);
  const g = new THREE.PMREMGenerator(renderer), t = g.fromScene(s, .02).texture; g.dispose(); return t;
}
function label(w, h, draw) { const c = Object.assign(document.createElement('canvas'), { width: w, height: h }); draw(c.getContext('2d')); const t = new THREE.CanvasTexture(c); t.colorSpace = THREE.SRGBColorSpace; t.flipY = false; t.anisotropy = 8; return t; }

export class Device {
  constructor(canvas, config) {
    this.canvas = canvas; this.config = config; this.calm = matchMedia('(prefers-reduced-motion: reduce)').matches;
    const r = this.renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true, powerPreference: 'high-performance' });
    r.toneMapping = THREE.NeutralToneMapping; r.outputColorSpace = THREE.SRGBColorSpace;
    this.scene = new THREE.Scene(); this.scene.environment = studio(r);
    this.key = new THREE.DirectionalLight('#ffffff', 1); this.key.position.set(-60, 110, 140); this.scene.add(this.key);
    this.rig = new THREE.Group(); this.scene.add(this.rig);
    this.camera = new THREE.PerspectiveCamera(24, 1, 10, 2000);
    this.parts = {}; this.held = new Map(); this.apart = 0; this.want = 0; this.spin = { x: 0, y: 0, vx: 0, vy: 0 };
    this.now = null; this.shot = 'hero'; this.pickable = true; this.dirty = 3; this.ray = new THREE.Raycaster();
    new ResizeObserver(() => this.resize()).observe(canvas); this.pointer();
  }
  async load(screen, progress) {
    const loader = new GLTFLoader().setMeshoptDecoder(MeshoptDecoder); let data = glb;
    if (typeof glb === 'string') {
      const res = await fetch(new URL(glb, document.baseURI)); if (!res.ok) throw new Error(`model: ${res.status}`);
      const total = +res.headers.get('content-length') || 4.6e6, chunks = []; let n = 0;
      for (const rd = res.body.getReader(); ;) { const { done, value } = await rd.read(); if (done) break; chunks.push(value); n += value.length; progress(clamp(n / total)); }
      data = new Uint8Array(await new Blob(chunks).arrayBuffer());
    }
    const root = (await loader.parseAsync(data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength), '')).scene; root.updateMatrixWorld(true);
    const meshes = []; root.traverse((o) => o.isMesh && meshes.push(o));
    const mats = {}; const aniso = this.renderer.capabilities.getMaxAnisotropy();
    for (const m of meshes) {
      const [part, mat] = m.name.split('|'), p = this.parts[part] ??= Object.assign(new THREE.Group(), { name: part });
      const w = m.matrixWorld.clone(); m.removeFromParent(); m.matrix.copy(w); m.matrix.decompose(m.position, m.quaternion, m.scale); p.add(m); m.userData.part = part;
      const key = `${part}|${mat}`; m.material = mats[key] ??= m.material.clone(); m.material.name = mat;
      if (m.material.map) m.material.map.anisotropy = aniso;
      if (/shell|cover|button|subframe/.test(mat)) { m.material = new THREE.MeshPhysicalMaterial({ name: mat, color: m.material.color, roughness: .46, metalness: 0, clearcoat: .25, clearcoatRoughness: .42 }); }
      if (mat === 'screen') {
        const t = this.screen = new THREE.CanvasTexture(screen); t.colorSpace = THREE.SRGBColorSpace; t.flipY = false; t.magFilter = THREE.NearestFilter; t.minFilter = THREE.LinearMipmapLinearFilter; t.anisotropy = aniso;
        m.material = new THREE.MeshStandardMaterial({ name: mat, map: t, roughness: .75, envMapIntensity: .8 });
      }
      if (mat === 'battery_label') m.material.map = label(560, 690, (c) => { c.fillStyle = '#eef0f1'; c.fillRect(0, 0, 560, 690); c.fillStyle = '#23262b'; c.font = '700 92px Archivo Variable, sans-serif'; c.fillText('NP-BJ1', 46, 130); c.font = '500 40px Archivo Variable, sans-serif'; ['Lithium ion', '3.7 V   2.6 Wh', '700 mAh'].forEach((s, i) => c.fillText(s, 48, 206 + i * 56)); c.fillStyle = '#7d97b8'; c.beginPath(); c.moveTo(0, 480); c.lineTo(280, 640); c.lineTo(560, 480); c.lineTo(560, 540); c.lineTo(280, 690); c.lineTo(0, 540); c.fill(); });
      if (mat === 'sd_label') m.material.map = label(360, 520, (c) => { c.fillStyle = '#23252a'; c.fillRect(0, 0, 360, 520); c.fillStyle = '#c0392b'; c.fillRect(0, 0, 360, 170); c.fillStyle = '#fff'; c.font = '700 74px Archivo Variable, sans-serif'; c.fillText('32 GB', 34, 280); c.font = '500 44px Archivo Variable, sans-serif'; c.fillText('microSD', 34, 350); });
    }
    for (const p of Object.values(this.parts)) { this.rig.add(p); const b = new THREE.Box3().setFromObject(p); p.userData.anchor = b.getCenter(V()); p.userData.box = b; }
    this.inner = ['pcb', 'display', 'sd', 'battery', 'interposer', 'standoffs', 'inserts', 'inserts_sub', 'screws_pcb', 'screws_back', 'magnets_cover', 'magnets_subframe', 'subframe'].map((n) => this.parts[n]);
    this.rig.position.z = 3.5; this.style(); this.resize();
  }
  style() {
    const { colours: c, light: l } = this.config, set = (n, v) => this.parts[n]?.children.forEach((m) => m.material.color.set(v));
    set('shell', c.shell); set('cover', c.shell); for (const b of ['btn_left', 'btn_center', 'btn_right']) set(b, c.buttons); set('subframe', c.subframe);
    for (const n of ['screws_back', 'screws_left', 'screws_right', 'screws_top', 'screws_pcb']) set(n, '#4a4d54');   // black in real life; lifted so they show on a dark page
    this.scene.environmentIntensity = l.room; this.key.intensity = l.key; this.renderer.toneMappingExposure = l.exposure; this.dirty = 3;
  }
  resize() {
    const w = this.canvas.clientWidth, h = this.canvas.clientHeight; if (!w || !h) return;
    this.renderer.setPixelRatio(Math.min(devicePixelRatio, w < 760 ? 2 : 1.75)); this.renderer.setSize(w, h, false); this.w = w; this.h = h; this.dirty = 3;
  }
  aim(name) { if (name !== this.shot) { this.shot = name; Object.assign(this.spin, { home: true, vx: 0, vy: 0 }); this.dirty = 3; } }

  pointer() {
    const el = this.canvas, at = (e) => { const b = el.getBoundingClientRect(); return new THREE.Vector2((e.clientX - b.left) / b.width * 2 - 1, 1 - (e.clientY - b.top) / b.height * 2); };
    const hit = (e) => { if (!this.parts.shell || !this.pickable) return null; this.ray.setFromCamera(at(e), this.camera); const h = this.ray.intersectObjects(Object.values(this.parts).filter((p) => p.visible && ['shell', 'btn_left', 'btn_center', 'btn_right', 'vol_up', 'vol_down', 'cover'].includes(p.name)), true)[0]; return h?.object.userData.part ?? null; };
    el.addEventListener('pointerdown', (e) => {
      const p = hit(e); el.focus({ preventScroll: true }); el.setPointerCapture(e.pointerId);
      if (p in PRESS && this.apart < .5) { this.held.set(e.pointerId, { btn: PRESS[p] }); this.onpress?.(PRESS[p], true); }
      else { this.held.set(e.pointerId, { x: e.clientX, y: e.clientY }); this.spin.home = false; el.classList.add('drag'); }
    });
    el.addEventListener('pointermove', (e) => {
      const h = this.held.get(e.pointerId);
      if (!h) { if (e.pointerType === 'mouse') el.classList.toggle('hot', hit(e) in PRESS && this.apart < .5); return; }
      if (h.btn !== undefined) return;
      this.spin.vy = (e.clientX - h.x) * .45; this.spin.vx = (e.clientY - h.y) * .3; this.spin.y += this.spin.vy; this.spin.x = clamp(this.spin.x + this.spin.vx, -70, 70); h.x = e.clientX; h.y = e.clientY; this.dirty = 3;
    });
    const up = (e) => { const h = this.held.get(e.pointerId); if (!h) return; this.held.delete(e.pointerId); if (h.btn !== undefined) this.onpress?.(h.btn, false); el.classList.remove('drag'); };
    for (const n of ['pointerup', 'pointercancel', 'lostpointercapture']) el.addEventListener(n, up);
    el.addEventListener('dblclick', (e) => { if (!(hit(e) in PRESS)) Object.assign(this.spin, { home: true, vx: 0, vy: 0 }); });
  }
  show(btn, on) { const n = Object.keys(PRESS).find((k) => PRESS[k] === btn); this.parts[n].userData.down = on; this.dirty = 3; }
  select(name) {
    this.selected = name; const keep = name && new Set([name, ...(PARTS.find((p) => p[0] === name)?.[3] ?? [])]);
    for (const p of Object.values(this.parts)) for (const m of p.children) { const dim = keep && !keep.has(p.name); if (m.material.transparent !== !!dim) { m.material.transparent = !!dim; m.material.needsUpdate = true; } m.material.opacity = dim ? .13 : 1; m.material.depthWrite = !dim; }
    this.dirty = 3;
  }
  /** Moves everything one step; draws only when something changed. */
  frame(dt) {
    if (!this.parts.shell) return;
    const k = (ms) => this.calm ? 1 : 1 - Math.exp(-dt / ms), s = this.spin, wide = this.w > 760, c = this.config.shots[this.shot];
    const goal = { ...c };
    if (this.shot === 'apart' && this.room) {              // fit the exploded view between the heading and the slider
      const r = this.room, q = this.config.explode.spread; goal.y += .5 - (r.top + r.bottom) / 2 / this.h;
      goal.distance = c.distance * this.h / 860 * Math.max(470 / (r.bottom - r.top), (wide ? 760 : 880) * (.35 + .65 * q) / r.width);
    } else if (!wide) { goal.x = 0; goal.y = .165; goal.distance = c.distance * 1.45 * Math.max(1, (this.h / this.w) / 1.9); }
    else goal.distance = c.distance / clamp((this.w / this.h) / 1.5, .55, 1);
    if (!this.now) this.now = { ...goal };
    let move = 0; for (const n of ['turn', 'tilt', 'distance', 'x', 'y']) { const d = goal[n] - this.now[n]; this.now[n] += d * k(260); move += Math.abs(d) * (n === 'x' || n === 'y' ? 100 : 1); }
    if (s.home) { const a = k(300); s.y = ((s.y + 180) % 360 + 360) % 360 - 180; move += Math.abs(s.x) + Math.abs(s.y); s.x -= s.x * a; s.y -= s.y * a; if (Math.abs(s.x) + Math.abs(s.y) < .02) { s.x = s.y = 0; s.home = false; } }
    else if (!this.held.size) { s.y += s.vy = clamp(s.vy * .92, -5, 5); s.vx = 0; move += Math.abs(s.vy); }
    const da = this.want - this.apart; this.apart += Math.abs(da) < .0005 ? da : da * k(this.slow ?? 90); move += Math.abs(da) * 100;
    for (const [n, [[a, b], ...stops]] of Object.entries(APART)) {
      const p = this.parts[n]; if (!p) continue; const t = ease(clamp((this.apart - a) / (b - a))) * stops.length, i = Math.min(stops.length - 1, Math.floor(t)), f = t - i, from = i ? stops[i - 1] : [0, 0, 0], q = this.config.explode.spread;
      p.position.set(...[0, 1, 2].map((j) => (from[j] + (stops[i][j] - from[j]) * f) * q));
      if (TRAVEL[n]) { const u = p.userData, d = (u.down ? 1 : 0) - (u.press ?? 0); u.press = (u.press ?? 0) + d * k(u.down ? 22 : 60); move += Math.abs(d); p.position.addScaledVector(TRAVEL[n], u.press); }
    }
    for (const p of this.inner) p.visible = this.apart > .001 || p.name === 'display' || p.name === 'pcb' || p.name.startsWith('screws');
    if (move > .004) this.dirty = 2;
    if (this.dirty <= 0) return false; this.dirty--;
    const turn = (this.now.turn + s.y) * D, tilt = clamp(this.now.tilt + s.x, -80, 80) * D, dist = this.now.distance;
    this.camera.aspect = this.w / this.h; this.camera.position.set(Math.sin(turn) * Math.cos(tilt) * dist, Math.sin(tilt) * dist, Math.cos(turn) * Math.cos(tilt) * dist); this.camera.lookAt(0, 0, 0);
    this.camera.setViewOffset(this.w, this.h, -this.now.x * this.w, this.now.y * this.h, this.w, this.h); this.camera.updateProjectionMatrix();
    this.key.position.copy(this.camera.position).normalize().multiplyScalar(140).add(V(-70, 120, 0));
    this.renderer.render(this.scene, this.camera); return true;
  }
  /** Where a part is on the page, in pixels. */
  place(name) { const p = this.parts[name], v = p.userData.anchor.clone(); if (name === 'shell') v.set(-14, 30, 4); if (name === 'pcb') v.set(-10, 26, 0); if (name === 'cover') v.set(12, -28, -10); if (name === 'magnets_cover') v.set(0, 28.4, -10); if (name === 'screws_back') v.set(-17.5, -30, -8); if (name === 'inserts') v.set(17.5, -30, 2); if (name === 'standoffs') v.set(-17.5, -30, -3); v.add(p.position).add(this.rig.position).project(this.camera); return [(v.x + 1) / 2 * this.w, (1 - v.y) / 2 * this.h]; }
}
