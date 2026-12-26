// The display's flat cable. In place it leaves the panel, bends through the slot in the board and comes back up to its connector.
// When the display comes off, the cable lets go of the connector, straightens, and is drawn out through the slot.
import * as THREE from 'three';
const N = 72, START = [-7.6, 2.36], FRONT = [-8.8, 6.34], TAIL = [-6.28, 6.22];     // mm, in the board's frame
const L1 = 1.15, R1 = .5, L2 = 1.66, R2 = 1.2, L3 = 9.25, B1 = R1 * Math.PI / 2, B2 = R2 * Math.PI / 2, LEN = L1 + B1 + L2 + B2 + L3;
export class Ribbon {
  constructor(brush) {
    const g = this.geo = new THREE.BufferGeometry(), idx = []; this.pos = new Float32Array(N * 4 * 3); this.nor = new Float32Array(N * 4 * 3); const uv = new Float32Array(N * 4 * 2);
    for (let i = 0; i < N; i++) for (let k = 0; k < 4; k++) { uv[(i * 4 + k) * 2] = k & 1; uv[(i * 4 + k) * 2 + 1] = i / (N - 1); }
    for (let i = 0; i + 1 < N; i++) { const a = i * 4, b = a + 4; idx.push(a, b, a + 1, a + 1, b, b + 1, a + 2, a + 3, b + 2, a + 3, b + 3, b + 2); }
    g.setAttribute('position', new THREE.BufferAttribute(this.pos, 3)); g.setAttribute('normal', new THREE.BufferAttribute(this.nor, 3)); g.setAttribute('uv', new THREE.BufferAttribute(uv, 2)); g.setIndex(idx);
    const c = Object.assign(document.createElement('canvas'), { width: 256, height: 512 }), x = c.getContext('2d'); x.fillStyle = '#a8661d'; x.fillRect(0, 0, 256, 512); x.fillStyle = '#c98a35'; for (let i = 0; i < 24; i++) x.fillRect(16 + i * 9.4, 0, 5, 512); x.fillStyle = '#d9b565'; for (let i = 0; i < 24; i++) x.fillRect(16 + i * 9.4, 0, 5.6, 40);
    const t = new THREE.CanvasTexture(c); t.colorSpace = THREE.SRGBColorSpace; t.anisotropy = 8;
    this.mesh = new THREE.Mesh(g, new THREE.MeshStandardMaterial({ name: 'polyimide', map: t, roughness: .42, metalness: .1, side: THREE.DoubleSide })); this.mesh.userData.part = 'display'; this.set(1, 1);
  }
  /** b1, b2: how far each bend is closed, 0 to 1. */
  set(b1, b2) {
    if (this.b1 === b1 && this.b2 === b2) return; this.b1 = b1; this.b2 = b2;
    let y = START[0], z = START[1], a = 0; const ds = LEN / (N - 1), sm = (t) => { t = Math.min(1, Math.max(0, t)); return t * t * (3 - 2 * t); };
    for (let i = 0; i < N; i++) {
      const s = i * ds, dy = -Math.cos(a), dz = -Math.sin(a), ny = -dz, nz = dy, e = sm((s - 1.5) / 2.3), x0 = FRONT[0] + (TAIL[0] - FRONT[0]) * e, x1 = FRONT[1] + (TAIL[1] - FRONT[1]) * e;
      for (let k = 0; k < 4; k++) { const o = (i * 4 + k) * 3, d = k < 2 ? .05 : -.05, q = k < 2 ? 1 : -1; this.pos.set([k & 1 ? x1 : x0, y + ny * d, z + nz * d], o); this.nor.set([0, ny * q, nz * q], o); }
      const m = 6; for (let j = 0; j < m; j++) { const t = s + (j + .5) * ds / m; if (t > L1 && t < L1 + B1) a += ds / m / R1 * b1; else if (t > L1 + B1 + L2 && t < L1 + B1 + L2 + B2) a += ds / m / R2 * b2; else if (t > LEN - L3 && b2 < 1) a += (1 - b2) * -.004; y -= Math.cos(a) * ds / m; z -= Math.sin(a) * ds / m; }
    }
    this.geo.attributes.position.needsUpdate = this.geo.attributes.normal.needsUpdate = true; this.geo.computeBoundingSphere();
  }
}
