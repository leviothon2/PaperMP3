// The mainboard page: every component separate, named and connected, from the V2 design files.
import * as THREE from 'three';
import glb from '../public/board.glb';
import data from './board-data.json';
import { loadGlb, metal } from './device.js';

const range = (p, s) => s.split(',').map((x) => p + x), C = {};
const val = (v, part, refs) => refs.forEach((r) => { C[r] = [v, part]; });
val('10 µF', 'GRM188R61E106KA73D', range('C', '1,2,3,33,38,47,55,56')); val('1 µF', 'GRM155R61H105KE05D', range('C', '4,23,24,25,26,27,29,30,31,32,39,40,41,42,43,45,46,50,54')); val('2.2 µF', 'GRM155R61E225KE11D', range('C', '5,6,7,8,9,12,13,16,51')); val('8 pF', 'GCM1555C1H8R0FA16D', ['C10', 'C11']); val('15 µF', 'GRM155R60G156ME15D', ['C14', 'C15']); val('100 nF', 'GRM155R71H104KE14J', range('C', '17,18,19,20,21,22,28,34,35,36,37,44,48,49,52,53'));
val('330 kΩ', 'FRC0402F3303TS', range('R', '1,11,12,13,19')); val('10 kΩ', 'RT0402BRD0710KL', range('R', '2,5,6,7,20')); val('47 kΩ', 'AC0402FR-0747KL', range('R', '3,4,8,10,14,15,16,17,18,21')); val('3 Ω', 'FRC0402F3R00TS', ['R9']); val('10 kΩ', '', ['THERM']); val('100 pF', '', ['NC']);
/** ref: [short name, title, part number, what it does] */
export const CHIPS = {
  MCU: ['Processor', 'STM32U575', 'STM32U575RGT6', 'An Arm Cortex-M33 at up to 160 MHz. It reads the card, decodes the music, runs the EQ and draws the screen.'],
  AMP: ['DAC', 'CS43131', 'CS43131-CNZR', 'Turns the digital music into sound and drives the headphones. It is also the clock for the whole audio path.'],
  PMIC: ['Power chip', 'nPM1300', 'nPM1300-QEAA-R', 'Charges the battery, measures how full it is, and makes the 1.8 V and 3.3 V supplies.'],
  LDO: ['Audio supply', 'TPS7A20', 'TPS7A2018PDBVR', 'A very quiet regulator that feeds only the analogue side of the DAC.'],
  X1: ['Audio crystal', '22.5792 MHz crystal', 'TXM40M0004252HBCEO00T', 'Sets the pitch of everything you hear. 22.5792 MHz is exactly 512 times 44.1 kHz.'],
  SDCARD: ['Card socket', 'microSD socket', 'WQ21801-B2180-7F', 'Holds the card with your music. A switch inside tells the processor when a card goes in.'],
  U1: ['Card level shifter', 'TXS02612', 'TXS02612RTWR', 'The processor speaks at 1.8 V and the card at 3.3 V. This chip translates between them.'],
  U2: ['Screen level shifter', 'TXB0106', 'TXB0106RGYR', 'Translates the processor’s 1.8 V signals to the 3.3 V the display needs.'],
  U3: ['USB protection', 'USBLC6-2SC6', 'USBLC6-2SC6', 'Soaks up static from the USB socket before it reaches the processor.'],
  USB: ['USB-C', 'USB-C socket', 'TYPEC-701-ARP16X7', 'Charging and copying files. The red ring seals it against the case.'],
  '3.5mm': ['Headphones', '3.5 mm jack', 'PJ-3401', 'Left, right, ground, and a contact that shows the DAC when a plug is in.'],
  EINK: ['Display connector', '24-pin display connector', '', 'The display’s flat cable comes through the slot and plugs in here.'],
  L1: ['', '2.2 µH inductor', 'LQM18PN2R2MGHD', 'Stores energy for the power chip’s 1.8 V converter.'], L2: ['', '2.2 µH inductor', 'LQM18PN2R2MGHD', 'Stores energy for the power chip’s 3.3 V converter.'],
  L3: ['Display booster', '10 µH inductor', 'PSTMAA201210-100MB', 'With Q1 and three diodes it makes the high voltages, positive and negative, that move the ink.'],
  Q1: ['', 'Transistor', 'AO3402', 'Switches the display booster’s coil on and off. The display controls it.'], D1: ['', 'Diode', 'B5819WS', 'Part of the display booster: makes the negative voltage.'], D2: ['', 'Diode', 'B5819WS', 'Part of the display booster: makes the negative voltage.'], D3: ['', 'Diode', 'B5819WS', 'Part of the display booster: makes the positive voltage.'],
  SW1: ['Play', 'Play button', 'SKRBACE010', 'Play, pause and select.'], SW2: ['Skip', 'Skip button', 'SKRBACE010', 'Next song, or down in a menu.'], SW3: ['Back', 'Back button', 'SKRBACE010', 'Previous song, or up in a menu.'],
  'VOL+': ['Volume up', 'Volume up switch', 'TSC017B04318AL', 'Pressed by the top of the volume rocker.'], 'VOL-': ['Volume down', 'Volume down switch', 'TSC017B04318AL', 'Pressed by the bottom of the volume rocker.'],
  BOOT: ['Boot button', 'Boot button', 'TS-1088-AR02016', 'Hold it while the board powers up to reach the processor’s built-in loader.'],
  THERM: ['', '10 kΩ resistor', '', 'Stands in for a battery temperature sensor.'], NC: ['', '100 pF capacitor', '', 'Sits beside the display booster’s current sensor.'],
};
export const LINKS = [
  ['Audio data', '#e4572e', ['I2S_CK', 'I2S_WS', 'I2S_SD', 'CLK_O', '$1N1459', '$1N1462'], 'Four wires (I²S). The DAC’s crystal sets the pace and the processor keeps up with it, so the timing never depends on the processor.'],
  ['Control', '#8e6bd8', ['SDA', 'SCL', 'INT', 'RST', 'GPIO0'], 'Two shared wires (I²C) carry settings to the DAC and the power chip. Extra lines let each of them call for attention.'],
  ['Memory card', '#2a9d5c', ['DAT0', 'DAT1', 'DAT2', 'CD/DAT3', 'CMD', 'CLK', 'DAT0_IN', 'DAT1_IN', 'DAT2_IN', 'CD/DAT3_IN', 'CMD_IN', 'CLK_IN', 'CD'], 'Four data lines, a command line and a clock. They pass through a level shifter on the way.'],
  ['Display', '#2b7bd6', ['CS', 'D/C', 'RES', 'SCL_1', 'SDA_1', 'OE', 'BUSY', 'E_CS', 'E_D/C', 'E_RES', 'E_SCL', 'E_SDA', 'E_BUSY', 'E_BS'], 'Pictures go out over SPI, through a level shifter. The display answers on one wire: busy, or done.'],
  ['Headphones', '#d9a02b', ['L', 'R', 'A_GND', '6'], 'Left and right straight from the DAC, with their own ground sense, plus the line that detects a plug.'],
  ['USB', '#c2418a', ['D+', 'D-', 'IN_D+', 'IN_D-', 'CC1', 'CC2'], 'Data runs through the static protection to the processor. Two more lines tell the power chip how much current the charger offers.'],
  ['Buttons', '#6c7a89', ['SW1', 'SW2', 'SW3', 'SW4', 'SW5'], 'Each switch pulls its own line to ground. The processor wakes from sleep on any of them.'],
  ['1.8 V supply', '#e0762f', ['+1.8V', '$1N1422'], 'Always on. Feeds the processor and the digital side of the DAC.'],
  ['3.3 V supply', '#d14b4b', ['+3.3V', '$1N1423'], 'For the display, the card and USB. Switched off in sleep.'],
  ['Battery and USB power', '#b58900', ['VBAT', '+5V', 'VCC'], 'The power chip picks the source and passes it on as VCC.'],
  ['Audio supply', '#1aa39a', ['V_AMP', '-VA', 'FILT+', 'FILT-', 'FLYP_VCP', 'FLYC_VCP', 'FLYN_VCP'], 'A separate quiet supply. The DAC also makes its own negative voltage, so the headphones need no large capacitors.'],
];
const POWER = { '+1.8V': '1.8 V', '+3.3V': '3.3 V', VCC: 'VCC', VBAT: 'the battery', '+5V': 'USB 5 V', V_AMP: 'the audio supply', '-VA': 'the DAC’s negative supply' }, NICE = { ...POWER, AGND: 'ground', '6': 'plug detect', 'CD/DAT3': 'DAT3', 'CD/DAT3_IN': 'DAT3 (card)', CD: 'card detect', CLK_O: 'audio clock', L: 'left', R: 'right', GPIO0: 'power interrupt', NRST: 'reset' };
export const PADS = { '+': 'Battery +', '-': 'Battery −', T: 'Battery sensor', '+1.8V': '1.8 V test pad', '+3.3V': '3.3 V test pad', VCC: 'VCC test pad', '+5V': '5 V test pad', RST: 'DAC reset pad', NRST: 'Reset pad', SHPHLD: 'Ship-mode pad', SWDIO: 'Debug: SWDIO', SWCLK: 'Debug: SWCLK', SWO: 'Debug: SWO', GND: 'Debug: ground', VDD: 'Debug: 1.8 V' };
export const nets = {}; for (const [ref, p] of Object.entries(data.parts)) for (const [num, net] of p[3]) if (net) (nets[net] ??= []).push([ref, num]);
export const netName = (n) => NICE[n] ?? (n.startsWith('$') ? 'direct' : n.replace(/^E_/, 'display ').replace(/_IN$/, ' (socket)'));
const others = (net, ref) => [...new Set(nets[net].map((x) => x[0]))].filter((r) => r !== ref);
export function describe(ref) {                                                       // title, part number, text
  if (CHIPS[ref]) return CHIPS[ref].slice(1); if (PADS[ref]) return [PADS[ref], '', 'Bare copper for a wire or a probe.'];
  const [v, part] = C[ref] ?? ['', ''], kind = ref[0] === 'R' ? 'resistor' : 'capacitor', two = [...new Set(data.parts[ref][3].map((p) => p[1]))], sup = two.find((n) => POWER[n]), sig = two.find((n) => !POWER[n] && n !== 'AGND'), chip = sig && others(sig, ref).find((r) => CHIPS[r]?.[0]);
  let t = `Between ${two.map(netName).join(' and ')}.`;
  if (kind === 'capacitor') { if (two.includes('AGND') && sup) t = `Keeps ${POWER[sup]} steady when chips nearby suddenly draw current.`; else if (sig && chip) t = `Holds a voltage the ${CHIPS[chip][0].toLowerCase()} needs.`; if (/^C1[01]$/.test(ref)) t = 'Tunes the audio crystal.'; if (/^C(2[3-7]|3[0-2])$/.test(ref)) t = 'Stores one of the display’s drive voltages.'; if (/^C[56]$|^C12$/.test(ref)) t = 'Moves charge around inside the DAC to make its negative supply.'; }
  else if (two.includes('AGND') && sig) t = `Holds ${netName(sig)} low when nothing drives it.`; else if (sup && sig) t = `Holds ${netName(sig)} high until something pulls it down.`;
  if (/^R[18]$/.test(ref)) t = 'Tells the power chip which voltage to start with.'; if (ref === 'R9') t = 'Measures the current in the display booster.'; if (ref === 'R20') t = 'Protects the processor from the display’s 3.3 V busy signal.'; if (ref === 'R2') t = 'Sets the display to 4-wire SPI.';
  return [`${v} ${kind}`, part, t];
}
export function wires(ref) { const seen = new Map(); for (const [num, net] of data.parts[ref]?.[3] ?? []) if (net) { if (!seen.has(net)) seen.set(net, []); seen.get(net).push(num); } return [...seen].map(([net, pins]) => ({ net, pins, to: others(net, ref) })).sort((a, b) => (a.net === 'AGND') - (b.net === 'AGND') || !!POWER[a.net] - !!POWER[b.net] || b.to.some((r) => CHIPS[r]?.[0]) - a.to.some((r) => CHIPS[r]?.[0]) || a.to.length - b.to.length); }

export class Board {
  constructor(device) { this.device = device; this.group = new THREE.Group(); this.meshes = {}; this.side = 1; this.all = false; this.lit = null; }
  async load(progress) {
    const root = await loadGlb(glb, progress), list = []; root.traverse((o) => o.isMesh && list.push(o));
    for (const m of list) { const [ref, mat] = m.name.split('|'), w = m.matrixWorld.clone(); m.removeFromParent(); m.matrix.copy(w); m.matrix.decompose(m.position, m.quaternion, m.scale); m.material = m.material.clone(); m.material.name = mat; if (m.material.map) m.material.map.anisotropy = 8; if (/^(steel|nickel)$/.test(mat)) metal(m.material, false, m.matrix); m.userData.ref = ref; (this.meshes[ref] ??= []).push(m); this.group.add(m); }
    this.boxes = {}; for (const [r, ms] of Object.entries(this.meshes)) if (r !== 'pcb') { const b = new THREE.Box3(); ms.forEach((m) => b.expandByObject(m)); this.boxes[r] = b; }
    this.wire = new THREE.Mesh(new THREE.BufferGeometry(), new THREE.MeshBasicMaterial({ vertexColors: true, transparent: true, depthTest: false, side: THREE.DoubleSide, toneMapped: false })); this.wire.renderOrder = 5; this.wire.frustumCulled = false; this.group.add(this.wire); this.device.scene.add(this.group); this.group.visible = false;
  }
  show(on) { const d = this.device; d.board = on; d.rig.visible = !on; this.group.visible = on; d.dirty = 3; }
  /** Lights up nets and parts; everything else steps back. */
  light(refs, wiresOn, colour = '#ffb020') {
    this.lit = refs?.length ? new Set(refs) : null;
    for (const [r, ms] of Object.entries(this.meshes)) for (const m of ms) { const dim = this.lit && !this.lit.has(r), base = r === 'pcb'; const o = dim && !base ? .16 : 1; if (base) m.material.color.setScalar(this.lit ? .38 : 1); if (m.material.transparent !== o < 1) { m.material.transparent = o < 1; m.material.needsUpdate = true; } m.material.opacity = o; }
    const P = [], K = [], col = new THREE.Color(), quad = (x0, y0, x1, y1, w, z, c, a) => { const l = Math.hypot(x1 - x0, y1 - y0) || 1, dx = (x1 - x0) / l, dy = (y1 - y0) / l, h = w / 2, e = h * .6, ax = x0 - dx * e, ay = y0 - dy * e, bx = x1 + dx * e, by = y1 + dy * e, nx = -dy * h, ny = dx * h; const q = [[ax + nx, ay + ny], [ax - nx, ay - ny], [bx + nx, by + ny], [bx + nx, by + ny], [ax - nx, ay - ny], [bx - nx, by - ny]]; for (const [x, y] of q) { P.push(x, y, z); K.push(c.r, c.g, c.b, a); } };
    for (const n of wiresOn ?? []) { col.set(colour); for (const [l, x0, y0, x1, y1, w] of data.tracks[n] ?? []) quad(x0, y0, x1, y1, Math.max(w, .2), [1.63, 1.1, .5, -.04][l], col, l === 1 || l === 2 ? .55 : 1); for (const [x, y] of data.vias[n] ?? []) if (n !== 'AGND') quad(x - .12, y, x + .12, y, .42, this.side ? -.05 : 1.64, col, 1); for (const [ref, num] of nets[n]) if (n !== 'AGND' || refs.length < 3) for (const p of data.parts[ref][3]) if (p[1] === n && (!this.lit || this.lit.has(ref))) quad(p[2] - .1, p[3], p[2] + .1, p[3], Math.min(p[4], .6) + .1, data.parts[ref][2] ? -.05 : 1.64, col, 1); }
    const g = this.wire.geometry; g.dispose(); g.setAttribute('position', new THREE.Float32BufferAttribute(P, 3)); g.setAttribute('color', new THREE.Float32BufferAttribute(K, 4)); this.wire.visible = P.length > 0; this.device.dirty = 3;
  }
  pick(at) { const d = this.device; d.ray.setFromCamera(at, d.camera); const h = d.ray.intersectObjects(Object.entries(this.meshes).flatMap(([, m]) => m), false)[0]; const r = h?.object.userData.ref; return r && r !== 'pcb' ? r : null; }
  /** Labels to draw now: [ref, text, x, y]. */
  labels() {
    const d = this.device, back = d.camera.position.z < 0 ? 1 : 0, out = []; for (const [ref, p] of Object.entries(data.parts)) {
      if (p[2] !== back && !/^(USB|3\.5mm|EINK)$/.test(ref) || ref === 'EINK' && !back) continue; const main = CHIPS[ref]?.[0], on = this.lit ? this.lit.has(ref) && (main || this.all || this.lit.size < 14) : this.all || main; if (!on) continue;
      const b = this.boxes[ref], v = b ? b.getCenter(new THREE.Vector3()) : new THREE.Vector3(p[0], p[1], 0); v.z = b ? (back ? b.min.z : b.max.z) : back ? -.1 : 1.7; const [x, y] = d.project(v); out.push([ref, main && !this.all ? main : PADS[ref] && !this.all ? PADS[ref] : ref, x, y]); } return out;
  }
}
