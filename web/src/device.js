// The 3D stage: the V2 assembly, its buttons, its screen and how it comes apart.
import * as THREE from 'three';
import { GLTFLoader } from 'three/examples/jsm/loaders/GLTFLoader.js';
import { MeshoptDecoder } from 'three/examples/jsm/libs/meshopt_decoder.module.js';
import glb from '../public/papermp3.glb';
import { BTN } from './player.js';
import { Ribbon } from './ribbon.js';

const V = (x, y, z) => new THREE.Vector3(x, y, z), D = Math.PI / 180, ease = (t) => t * t * (3 - 2 * t), clamp = (v, a = 0, b = 1) => Math.min(b, Math.max(a, v)), seg = (t, a, b) => ease(clamp((t - a) / (b - a)));
// Parts that travel with another part until their own turn comes
const RIDES = { magnets_cover: 'cover', inserts: 'shell', btn_left: 'shell', btn_center: 'shell', btn_right: 'shell', rocker: 'shell', screws_left: 'shell', screws_right: 'shell', screws_top: 'shell',
  magnets_subframe: 'subframe', inserts_sub: 'subframe', inserts_subl: 'subframe', inserts_subr: 'subframe', interposer: 'subframe', screws_back: 'subframe' };
// [from, to, movement in mm] on a slider from 0 to 1: cover, battery and outside screws, midframe and front together, battery board and
// inside screws, then the small parts. Magnets and inserts come last. The mainboard never moves.
const APART = {
  cover: [[.045, .15, [0, 0, -96]]], battery: [[.13, .26, [0, 0, -72]]],
  screws_left: [[.17, .28, [-17, 0, 0]]], screws_right: [[.17, .28, [17, 0, 0]]], screws_top: [[.17, .28, [0, 12, 0]]],
  subframe: [[.28, .46, [0, 0, -38]]], shell: [[.28, .46, [0, 0, 64]]],
  interposer: [[.44, .57, [0, -15, 0]]], screws_back: [[.44, .57, [0, 0, -17]]],
  btn_left: [[.53, .66, [0, 0, -20]]], btn_center: [[.53, .66, [0, 0, -20]]], btn_right: [[.53, .66, [0, 0, -20]]], rocker: [[.53, .57, [-2.4, 0, 0]], [.57, .67, [0, 0, -12]]],
  sd: [[.55, .62, [16, 0, 0]], [.62, .7, [4, 0, -9]]], standoffs: [[.6, .71, [0, 0, -13]]], screws_pcb: [[.6, .71, [0, 0, -11]]],
  display: [[.7, .85, [0, 0, 24]]],
  magnets_cover: [[.87, 1, [0, 0, 13]]], magnets_subframe: [[.87, 1, [0, 0, -11]]], inserts: [[.87, 1, [0, 0, -13]]], inserts_sub: [[.87, 1, [0, 8, 0]]], inserts_subl: [[.87, 1, [-8, 0, 0]]], inserts_subr: [[.87, 1, [8, 0, 0]]],
};
// The subframe slopes away by 10.8 degrees under one corner of the cover. Press there, where the two lines are, and the cover rocks open along this edge.
const HINGE = V(12.5, 25.7, -8.9), AXIS = V(16.78, -15.44, 0).normalize(), ROCK = 10.8 * D;
export const PARTS = [
  ['shell', 'Shell', '3D printed. The edges are G3 curves, so reflections run across them without a kink.'],
  ['btn_center', 'Buttons', 'Back, play and skip press three tactile switches on the board. The volume rocker is a single metal part from an iPhone 4.', ['btn_left', 'btn_right', 'rocker']],
  ['inserts', 'Heat-set inserts', 'Eight M2 brass inserts, melted into the shell and subframe.', ['inserts_sub', 'inserts_subl', 'inserts_subr']],
  ['display', 'Display', '1.54 inch e-paper, 200 × 200. Its cable folds through a slot in the board.'],
  ['pcb', 'Mainboard V2', 'Processor, DAC and power chip on four layers, 40 × 65 mm.'],
  ['standoffs', 'Standoffs', 'Two 5 mm brass standoffs join the board to the subframe.', ['screws_pcb']],
  ['subframe', 'Subframe', 'Holds the battery and leaves a window to the microSD card.'],
  ['interposer', 'Battery board', 'Spring pins on both sides, so the battery needs no wires.'],
  ['sd', 'microSD card', 'Holds music, podcasts, playlists and settings.'],
  ['battery', 'Battery', 'Sony NP-BJ1 or Nikon EN-EL19 camera battery. Lifts out without tools.'],
  ['screws_back', 'Screws', 'Ten M2 screws with Torx heads. Four of them also hold the back cover, because magnets grip steel.', ['screws_left', 'screws_right', 'screws_top']],
  ['magnets_cover', 'Magnets', 'Ten 5 × 1 mm magnets: seven in the cover and three in the subframe.', ['magnets_subframe']],
  ['cover', 'Back cover', 'Press the corner with the two lines and it rocks open. Magnets hold it shut.'],
];
const PRESS = { btn_left: BTN.back, btn_center: BTN.play, btn_right: BTN.skip }, BUTTONS = ['btn_left', 'btn_center', 'btn_right', 'rocker'];

function studio(renderer) {                               // softboxes: long lights that show how the edges curve
  const s = new THREE.Scene(); s.background = new THREE.Color('#5b5d61');
  const panel = (w, h, p, k, c = '#ffffff') => { const m = new THREE.Mesh(new THREE.PlaneGeometry(w, h), new THREE.MeshBasicMaterial({ color: new THREE.Color(c).multiplyScalar(k), side: 2 })); m.position.set(...p); m.lookAt(0, 0, 0); s.add(m); };
  panel(9, 3, [0, 9, 3], 9); panel(1.1, 12, [-9, 1, 4], 11); panel(1.6, 10, [9, 0, 2], 7, '#fff3e2'); panel(8, 1, [0, -3, 10], 2.2); panel(10, 5, [0, 2, -10], 3, '#dfe9ff'); panel(16, 16, [0, -10, 0], .35);
  const g = new THREE.PMREMGenerator(renderer), t = g.fromScene(s, .02).texture; g.dispose(); return t;
}
function label(w, h, draw) { const c = Object.assign(document.createElement('canvas'), { width: w, height: h }); draw(c.getContext('2d')); const t = new THREE.CanvasTexture(c); t.colorSpace = THREE.SRGBColorSpace; t.flipY = false; t.anisotropy = 8; return t; }

/** Brushed (streaks along y) or bead-blasted metal, worked out in the shader so it stays sharp at any size. */
export function metal(m, blast, local) {
  m.onBeforeCompile = (s) => {
    s.uniforms.uLocal = { value: local };
    s.vertexShader = s.vertexShader.replace('#include <common>', '#include <common>\nuniform mat4 uLocal; varying vec3 vObj;').replace('#include <begin_vertex>', '#include <begin_vertex>\nvObj = (uLocal * vec4(position, 1.)).xyz;');
    s.fragmentShader = s.fragmentShader.replace('#include <common>', `#include <common>
varying vec3 vObj;
float h1(float n) { return fract(sin(n * 127.1) * 43758.5453); }
float n1(float x) { float i = floor(x), f = fract(x); return mix(h1(i), h1(i + 1.), f * f * (3. - 2. * f)) - .5; }
float streak(float x, float y) { float w = fwidth(x); return n1(x * 26.) * (1. - smoothstep(.01, .05, w)) + .8 * n1(x * 61. + floor(y * .35) * 7.) * (1. - smoothstep(.004, .02, w)); }
float grain(vec3 p) { vec3 i = floor(p); return fract(sin(dot(i, vec3(12.9898, 78.233, 37.719))) * 43758.5453) - .5; }`)
      .replace('#include <roughnessmap_fragment>', `#include <roughnessmap_fragment>
float brush = ${blast ? 'grain(vObj * 15.) * (1. - smoothstep(.05, .2, fwidth(vObj.y))) + .7 * grain(vObj * 29.) * (1. - smoothstep(.02, .1, fwidth(vObj.y)))' : 'streak(vObj.x + vObj.z * 1.07, vObj.y)'};
roughnessFactor = clamp(roughnessFactor + brush * ${blast ? '.09' : '.22'}, .2, 1.); diffuseColor.rgb *= 1. + brush * ${blast ? '.11' : '.20'};`)
      .replace('#include <normal_fragment_maps>', `#include <normal_fragment_maps>\n${blast ? '' : 'normal = normalize(normal + brush * .05 * normalize(cross(normal, vec3(0., 1., .01))));'}`);
  };
  m.customProgramCacheKey = () => (blast ? 'blast' : 'brush'); return m;
}
const BRUSH = /^(steel|nickel|brass|battery|rocker)$/, BLAST = /^(rocker_cap|black_steel)$/;
export async function loadGlb(url, progress = () => {}) {
  const parse = async (d) => { const root = (await new GLTFLoader().setMeshoptDecoder(MeshoptDecoder).parseAsync(d, '')).scene; root.updateMatrixWorld(true); return root; };
  if (typeof url !== 'string') return parse(url.slice().buffer);                      // packed into the script
  const res = await fetch(new URL(url, document.baseURI)); if (!res.ok) throw new Error(`model: ${res.status}`);
  const total = +res.headers.get('content-length') || 4.6e6, chunks = []; let n = 0;
  for (const rd = res.body.getReader(); ;) { const { done, value } = await rd.read(); if (done) break; chunks.push(value); n += value.length; progress(clamp(n / total)); }
  return parse(await new Blob(chunks).arrayBuffer());
}

export class Device {
  constructor(canvas, config) {
    this.canvas = canvas; this.config = config; this.calm = matchMedia('(prefers-reduced-motion: reduce)').matches;
    const r = this.renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true, powerPreference: 'high-performance' });
    r.toneMapping = THREE.NeutralToneMapping; r.outputColorSpace = THREE.SRGBColorSpace;
    this.scene = new THREE.Scene(); this.scene.environment = studio(r);
    this.key = new THREE.DirectionalLight('#ffffff', 1); this.key.position.set(-60, 110, 140); this.scene.add(this.key);
    this.rig = new THREE.Group(); this.scene.add(this.rig);
    this.camera = new THREE.PerspectiveCamera(24, 1, 5, 2000);
    this.parts = {}; this.held = new Map(); this.apart = 0; this.want = 0; this.open = 0; this.wantOpen = 0; this.spin = { x: 0, y: 0, vx: 0, vy: 0 }; this.rock = 0; this.zoom = 1;
    this.now = null; this.shot = 'hero'; this.dirty = 3; this.ray = new THREE.Raycaster();
    new ResizeObserver(() => this.resize()).observe(canvas); this.pointer();
  }
  async load(screen, progress) {
    const root = await loadGlb(glb, progress), meshes = []; root.traverse((o) => o.isMesh && meshes.push(o));
    const mats = {}, aniso = this.renderer.capabilities.getMaxAnisotropy();
    for (const m of meshes) {
      const [part, mat] = m.name.split('|'), p = this.parts[part] ??= Object.assign(new THREE.Group(), { name: part });
      const w = m.matrixWorld.clone(); m.removeFromParent(); m.matrix.copy(w); m.matrix.decompose(m.position, m.quaternion, m.scale); p.add(m); m.userData.part = part;
      const key = `${part}|${mat}`; m.material = mats[key] ??= m.material.clone(); m.material.name = mat;
      if (m.material.map) m.material.map.anisotropy = aniso;
      if (BRUSH.test(mat)) metal(m.material, false, m.matrix); else if (BLAST.test(mat)) metal(m.material, true, m.matrix);
      if (/shell|cover|button|subframe/.test(mat)) { m.material = new THREE.MeshPhysicalMaterial({ name: mat, color: m.material.color, roughness: .46, metalness: 0, clearcoat: .25, clearcoatRoughness: .42 }); }
      if (mat === 'screen') {
        const t = this.screen = new THREE.CanvasTexture(screen); t.colorSpace = THREE.SRGBColorSpace; t.flipY = false; t.magFilter = THREE.NearestFilter; t.minFilter = THREE.LinearMipmapLinearFilter; t.anisotropy = aniso;
        m.material = new THREE.MeshStandardMaterial({ name: mat, map: t, roughness: .75, envMapIntensity: .8 });
      }
      if (mat === 'battery_label') m.material.map = label(560, 760, (c) => { c.fillStyle = '#eef0f1'; c.fillRect(0, 0, 560, 760); c.fillStyle = '#23262b'; c.font = '700 84px Archivo Variable, sans-serif'; c.fillText('NP-BJ1', 40, 130); c.font = '500 38px Archivo Variable, sans-serif'; ['Lithium ion', '3.7 V   2.6 Wh', '700 mAh'].forEach((s, i) => c.fillText(s, 42, 206 + i * 56)); c.fillStyle = '#7391b8'; c.beginPath(); c.moveTo(0, 520); c.lineTo(280, 690); c.lineTo(560, 520); c.lineTo(560, 590); c.lineTo(280, 760); c.lineTo(0, 590); c.fill(); });
      if (mat === 'sd_label') m.material.map = label(360, 520, (c) => { c.fillStyle = '#23252a'; c.fillRect(0, 0, 360, 520); c.fillStyle = '#c0392b'; c.fillRect(0, 0, 360, 170); c.fillStyle = '#fff'; c.font = '700 74px Archivo Variable, sans-serif'; c.fillText('32 GB', 34, 280); c.font = '500 44px Archivo Variable, sans-serif'; c.fillText('microSD', 34, 350); });
    }
    this.ribbon = new Ribbon(); this.parts.display.add(this.ribbon.mesh);
    for (const p of Object.values(this.parts)) { this.rig.add(p); p.userData.anchor = new THREE.Box3().setFromObject(p).getCenter(V()); }
    for (const [a, b] of Object.entries(RIDES)) this.parts[b].add(this.parts[a]);
    this.inner = ['sd', 'battery', 'interposer', 'standoffs', 'inserts', 'inserts_sub', 'inserts_subl', 'inserts_subr', 'screws_pcb', 'screws_back', 'magnets_cover', 'magnets_subframe', 'subframe'].map((n) => this.parts[n]);
    this.rig.position.z = 3.5; this.style(); this.resize();
  }
  /** The meshes of a part, without those of the parts that ride on it. */
  meshes(n) { return this.parts[n].children.filter((m) => m.isMesh); }
  style() {
    const { colours: c, light: l } = this.config, set = (n, v) => this.meshes(n).forEach((m) => m.material.color.set(v));
    set('shell', c.shell); set('cover', c.shell); for (const b of ['btn_left', 'btn_center', 'btn_right']) set(b, c.buttons); set('subframe', c.subframe);
    for (const n of ['screws_back', 'screws_left', 'screws_right', 'screws_top', 'screws_pcb']) set(n, '#4a4d54');   // black in real life; lifted so they show on a dark page
    this.scene.environmentIntensity = l.room; this.key.intensity = l.key; this.renderer.toneMappingExposure = l.exposure; this.dirty = 3;
  }
  resize() {
    const w = this.canvas.clientWidth, h = this.canvas.clientHeight; if (!w || !h) return;
    this.renderer.setPixelRatio(Math.min(devicePixelRatio, w < 760 ? 2 : 1.75)); this.renderer.setSize(w, h, false); this.w = w; this.h = h; this.dirty = 3;
  }
  aim(name) { if (name !== this.shot) { this.shot = name; this.zoom = 1; this.home(); } }
  home() { Object.assign(this.spin, { home: true, vx: 0, vy: 0 }); this.dirty = 3; }

  pointer() {
    const el = this.canvas, at = (e) => { const b = el.getBoundingClientRect(); return new THREE.Vector2((e.clientX - b.left) / b.width * 2 - 1, 1 - (e.clientY - b.top) / b.height * 2); };
    const hit = (e) => {                                   // the button under the pointer, or null
      if (!this.parts.shell || this.board || this.apart > .3) return null; this.ray.setFromCamera(at(e), this.camera);
      const h = this.ray.intersectObjects(['shell', 'cover', ...BUTTONS].flatMap((n) => this.meshes(n)), false)[0], n = h?.object.userData.part; if (!BUTTONS.includes(n)) return null;
      return n === 'rocker' ? (this.parts.shell.worldToLocal(h.point).y > this.parts.rocker.userData.anchor.y ? BTN.up : BTN.down) : PRESS[n];
    };
    let moved = 0;
    el.addEventListener('pointerdown', (e) => {
      const b = hit(e); el.focus({ preventScroll: true }); el.setPointerCapture(e.pointerId); moved = 0;
      if (b !== null) { this.held.set(e.pointerId, { btn: b }); this.onpress?.(b, true); } else { this.held.set(e.pointerId, { x: e.clientX, y: e.clientY }); this.spin.home = false; el.classList.add('drag'); }
    });
    el.addEventListener('pointermove', (e) => {
      const h = this.held.get(e.pointerId);
      if (!h) { if (e.pointerType === 'mouse') { el.classList.toggle('hot', this.board ? !!this.onhover?.(at(e)) : hit(e) !== null); } return; }
      if (h.btn !== undefined) return;
      if (this.canzoom && this.held.size === 2) {          // pinch
        const [p, q] = [...this.held.values()], d0 = Math.hypot(p.x - q.x, p.y - q.y); h.x = e.clientX; h.y = e.clientY; const d1 = Math.hypot(p.x - q.x, p.y - q.y); if (d0 > 5 && d1 > 5) this.zoom = clamp(this.zoom * d0 / d1, .3, 1.6); moved += 9; this.dirty = 3; return;
      }
      const dx = e.clientX - h.x, dy = e.clientY - h.y; moved += Math.abs(dx) + Math.abs(dy);
      this.spin.vy = -dx * .45; this.spin.vx = dy * .3; this.spin.y += this.spin.vy; this.spin.x = clamp(this.spin.x + this.spin.vx, -75, 75); h.x = e.clientX; h.y = e.clientY; this.dirty = 3;
    });
    const up = (e) => { const h = this.held.get(e.pointerId); if (!h) return; this.held.delete(e.pointerId); if (h.btn !== undefined) this.onpress?.(h.btn, false); else if (e.type === 'pointerup' && moved < 6) this.ontap?.(at(e)); el.classList.remove('drag'); };
    for (const n of ['pointerup', 'pointercancel', 'lostpointercapture']) el.addEventListener(n, up);
    el.addEventListener('dblclick', (e) => { if (hit(e) === null) this.home(); });
    el.addEventListener('wheel', (e) => { if (!this.canzoom) return; e.preventDefault(); this.zoom = clamp(this.zoom * Math.exp(e.deltaY * .0012), .3, 1.6); this.dirty = 3; }, { passive: false });
  }
  show(btn, on) { const n = Object.keys(PRESS).find((k) => PRESS[k] === btn); if (!this.parts.shell) return; if (n) this.parts[n].userData.down = on; else this.parts.rocker.userData.down = on ? (btn === BTN.up ? 1 : -1) : 0; this.dirty = 3; }
  select(name) {
    this.selected = name; const keep = name && new Set([name, ...(PARTS.find((p) => p[0] === name)?.[3] ?? [])]);
    for (const n of Object.keys(this.parts)) for (const m of this.meshes(n)) { const dim = keep && !keep.has(n); if (m.material.transparent !== !!dim) { m.material.transparent = !!dim; m.material.needsUpdate = true; } m.material.opacity = dim ? .13 : 1; m.material.depthWrite = !dim; }
    this.dirty = 3;
  }
  /** Moves everything one step; draws only when something changed. */
  frame(dt) {
    if (!this.parts.shell) return;
    const k = (ms) => this.calm ? 1 : 1 - Math.exp(-dt / ms), s = this.spin, wide = this.w > 760, c = this.config.shots[this.shot] ?? this.config.shots.play;
    const goal = { ...c };
    if (this.shot === 'apart' && this.room) {              // fit the exploded view between the heading and the slider
      const r = this.room, q = this.config.explode.spread; goal.y += .5 - (r.top + r.bottom) / 2 / this.h;
      goal.distance = c.distance * this.h / 860 * Math.max(490 / (r.bottom - r.top), (wide ? 790 : 900) * (.35 + .65 * q) / r.width);
    } else if (!wide) { goal.x = 0; goal.y = c.phoneY ?? .165; goal.distance = c.distance * 1.45 * (c.phone ?? 1) * Math.max(1, (this.h / this.w) / 1.9); }
    else goal.distance = c.distance / clamp((this.w / this.h) / 1.5, .55, 1);
    goal.distance *= this.zoom * (1 + .34 * this.wantOpen); if (wide) goal.x += .015 * this.wantOpen;
    if (!this.now) this.now = { ...goal };
    let move = 0; for (const n of ['turn', 'tilt', 'distance', 'x', 'y']) { const d = goal[n] - this.now[n]; this.now[n] += d * k(260); move += Math.abs(d) * (n === 'x' || n === 'y' ? 100 : 1); }
    if (s.home) { const a = k(300); s.y = ((s.y + 180) % 360 + 360) % 360 - 180; move += Math.abs(s.x) + Math.abs(s.y); s.x -= s.x * a; s.y -= s.y * a; if (Math.abs(s.x) + Math.abs(s.y) < .02) { s.x = s.y = 0; s.home = false; } }
    else if (!this.held.size) { s.y += s.vy = clamp(s.vy * .92, -5, 5); s.vx = 0; move += Math.abs(s.vy); }
    const da = this.want - this.apart; this.apart += Math.abs(da) < .0005 ? da : da * k(this.slow ?? 90); move += Math.abs(da) * 100;
    const dn = this.wantOpen - this.open; this.open = this.calm ? this.wantOpen : clamp(this.open + Math.sign(dn) * Math.min(Math.abs(dn), dt / (dn > 0 ? 2600 : 900))); move += Math.abs(dn) * 100;
    this.pose(k); if (move > .004) this.dirty = 2;
    if (this.dirty <= 0) return false; this.dirty--;
    const turn = (this.now.turn + s.y) * D, tilt = clamp(this.now.tilt + s.x, -85, 85) * D, dist = this.now.distance;
    this.camera.aspect = this.w / this.h; this.camera.position.set(Math.sin(turn) * Math.cos(tilt) * dist, Math.sin(tilt) * dist, Math.cos(turn) * Math.cos(tilt) * dist); this.camera.lookAt(0, 0, 0);
    this.camera.setViewOffset(this.w, this.h, -this.now.x * this.w, this.now.y * this.h, this.w, this.h); this.camera.updateProjectionMatrix();
    this.key.position.copy(this.camera.position).normalize().multiplyScalar(140).add(V(-70, 120, 0));
    this.renderer.render(this.scene, this.camera); return true;
  }
  pose(k) {
    const t = this.apart, o = this.open, q = this.config.explode.spread, P = this.parts;
    for (const [n, list] of Object.entries(APART)) { const p = P[n], v = [0, 0, 0]; for (const [a, b, d] of list) { const f = seg(t, a, b) * q; v[0] += d[0] * f; v[1] += d[1] * f; v[2] += d[2] * f; } p.position.set(...v); p.quaternion.identity(); }
    // the cover rocks on the sloped corner, then lifts away
    const lift = seg(t, .045, .15), away = seg(o, .2, .62), angle = Math.max(ROCK * seg(t, 0, .05) * (1 - seg(t, .1, .15)), ROCK * seg(o, 0, .18) + away * .3);
    if (angle > 0) { const c = P.cover, turn = new THREE.Quaternion().setFromAxisAngle(AXIS, angle); c.quaternion.copy(turn); c.position.add(HINGE.clone().sub(HINGE.clone().applyQuaternion(turn))); c.position.z -= 4 * Math.sin(Math.PI * lift); }
    P.cover.position.add(this.w < 1100 ? V(4 * away, 74 * away, -30 * away) : V(19 * away, 15 * away, -30 * away));
    // in the back view the battery then tips out by its finger notch
    const tip = seg(o, .5, .72), out = seg(o, .68, 1); if (tip) { const b = P.battery, e = V(0, -26, -5.8), turn = new THREE.Quaternion().setFromAxisAngle(V(1, 0, 0), -.32 * tip + .1 * out); b.quaternion.copy(turn); b.position.add(e.clone().sub(e.clone().applyQuaternion(turn))).add(V(-24 * out, -17 * out, -30 * out)); }
    for (const n of Object.keys(PRESS)) { const u = P[n].userData, d = (u.down ? 1 : 0) - (u.press ?? 0); u.press = (u.press ?? 0) + d * k(u.down ? 22 : 60); if (Math.abs(d) > .002) this.dirty = 2; P[n].position.z -= .55 * u.press; }
    const r = P.rocker, d = (r.userData.down ?? 0) - this.rock; this.rock += d * k(r.userData.down ? 22 : 60); if (Math.abs(d) > .002) this.dirty = 2; if (this.rock) { const a = r.userData.anchor, turn = new THREE.Quaternion().setFromAxisAngle(V(0, 0, 1), .07 * this.rock); r.quaternion.copy(turn); r.position.add(a.clone().sub(a.clone().applyQuaternion(turn))); }
    this.ribbon.set(1 - .8 * seg(t, .84, .95), 1 - seg(t, .61, .7));
    const shut = t < .002 && o < .002; for (const p of this.inner) p.visible = !shut; if (shut) P.screws_back.visible = false;
  }
  /** Where a part is on the page, in pixels. */
  place(name) {
    const p = this.parts[name], v = p.userData.anchor.clone(), at = { shell: [-14, 30, 4], pcb: [-10, 26, 0], cover: [12, -28, -10], magnets_cover: [0, 28.4, -10], screws_back: [-17.5, -30, -8], inserts: [17.5, -30, 2], standoffs: [-17.5, -30, -3], display: [0, 20, 2.5] }[name]; if (at) v.set(...at);
    p.updateWorldMatrix(true, false); return this.project(v.applyMatrix4(p.matrixWorld));
  }
  project(v) { v.project(this.camera); return [(v.x + 1) / 2 * this.w, (1 - v.y) / 2 * this.h]; }
}
