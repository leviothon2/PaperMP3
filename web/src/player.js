// The firmware running in the page: buttons in, screen and sound out.
import createPlayer from '../public/emulator.js';
import wasm from '../public/emulator.wasm';
import beChillin from '../audio/be-chillin.mp3'; import waltz from '../audio/isolation-waltz.mp3'; import painting from '../audio/painting-room.mp3'; import sunshine from '../audio/city-sunshine.mp3';
import frogs from '../audio/frogs-legs-rag.mp3'; import venice from '../audio/night-in-venice.mp3'; import shenzhen from '../audio/shenzhen-nightlife.mp3'; import bleu from '../audio/bleu.mp3';
import slow from '../audio/slow-screens.mp3'; import workshop from '../audio/workshop-hour.mp3'; import tide from '../audio/tide-tables.mp3';

export const MUSIC = { 'Be Chillin': beChillin, 'Isolation Waltz': waltz, 'Painting Room': painting, 'City Sunshine': sunshine, 'Frogs Legs Rag': frogs, 'Night in Venice': venice, 'Shenzhen Nightlife': shenzhen, Bleu: bleu };
export const PODCASTS = { 'Slow Screens 3 - Why e-paper waits': slow, 'The Workshop Hour 8 - Let the metal do it': workshop, 'Tide Tables 19 - Low water': tide };

export const BTN = { play: 0, skip: 1, back: 2, down: 3, up: 4 };
const EVENTS = ['', 'press', 'long press', 'double press', 'repeat', 'both skip keys'];
const NAMES = ['Play', 'Skip', 'Back', 'Volume down', 'Volume up'];

export class Player extends EventTarget {
  async start() {
    const opt = typeof wasm === 'string' ? { locateFile: () => new URL(wasm, document.baseURI).href } : { wasmBinary: wasm };
    this.m = await createPlayer(opt);
    this.m._emu_init();
    this.canvas = Object.assign(document.createElement('canvas'), { width: 200, height: 200 });
    this.ctx = this.canvas.getContext('2d', { willReadFrequently: true });
    this.image = this.ctx.createImageData(200, 200); this.image.data.fill(255);
    this.ink = new Float32Array(40000).fill(1); this.ghost = new Float32Array(40000); this.target = new Float32Array(40000).fill(1);
    this.queue = []; this.flash = -1; this.calm = matchMedia('(prefers-reduced-motion: reduce)').matches; this.changed = true; this.state = this.read();
  }
  press(b, on) { this.queue.push([performance.now(), b, on ? 1 : 0]); }
  /** Brings the firmware's clock up to now, with each button change at the moment it happened, even when frames are slow. */
  advance() {
    const m = this.m, now = performance.now(); this.clock = Math.max(this.clock ?? now, now - 1000);
    const to = (t) => { const n = Math.floor(t - this.clock); if (n > 0) { m._emu_tick(n); this.clock += n; } };
    for (const [t, b, on] of this.queue.splice(0)) { to(t); m._emu_set_button(b, on); }
    to(now);
  }
  read() { return JSON.parse(this.m.UTF8ToString(this.m._emu_status_json())); }
  log(text) { this.dispatchEvent(new CustomEvent('log', { detail: text })); }

  /** Runs the firmware for dt milliseconds and moves the ink. Returns true when the picture changed. */
  tick(dt) {
    const m = this.m; this.advance();
    for (let e; (e = m._emu_take_button_event()) >= 0;) this.log(`${NAMES[e >> 4]}: ${EVENTS[e & 15]}`);
    const r = m._emu_take_refresh_event();
    if (r) {
      const p = m._emu_render_rgba(0), px = m.HEAPU8, t = this.target; let n = 0;
      for (let i = 0; i < 40000; i++) {
        const v = px[p + i * 4] / 255;
        if (v !== t[i]) { n++; if (!(r & 2)) this.ghost[i] = Math.max(-.06, Math.min(.06, this.ghost[i] + (t[i] - v) * .035)); t[i] = v; }
      }
      if (r & 2) { this.flash = this.calm ? -1 : 0; this.ghost.fill(0); this.log('Screen: full refresh'); } else if (n) this.log(`Screen: ${n.toLocaleString('en')} pixels changed`);
      this.moving = true;
    }
    if (!this.moving) return false;
    // e-paper: a clean refresh drives the panel dark and light before the picture; a fast one only moves what changed
    const k = 1 - Math.exp(-dt / 75), ink = this.ink, t = this.target, g = this.ghost, d = this.image.data; let phase = 0, rest = 0;
    if (this.flash >= 0) { this.flash += dt; phase = this.flash < 220 ? 1 : this.flash < 440 ? 2 : this.flash < 640 ? 3 : 0; if (!phase) this.flash = -1; }
    for (let i = 0; i < 40000; i++) {
      const goal = phase === 1 ? 1 - t[i] : phase === 2 ? 0 : phase === 3 ? 1 : t[i] + g[i], e = goal - ink[i];
      ink[i] += e * k; if (e > .01 || e < -.01) rest++;
      const v = Math.max(0, Math.min(1, ink[i])), o = i * 4; d[o] = 30 + v * 194; d[o + 1] = 30 + v * 193; d[o + 2] = 31 + v * 184;
    }
    this.moving = rest > 0 || this.flash >= 0;
    this.ctx.putImageData(this.image, 0, 0);
    return true;
  }

  // ---- sound: the same 32-bit EQ code as the player, fed in small blocks
  async sound(on) {
    if (on && !this.audio) {
      const a = this.audio = new AudioContext({ sampleRate: 48000 });
      this.analyser = Object.assign(a.createAnalyser(), { fftSize: 4096, smoothingTimeConstant: .82 }); this.analyser.connect(a.destination);
      this.gain = a.createGain(); this.gain.connect(this.analyser);
      this.block = 2048; this.buf = this.m._malloc(this.block * 8); this.next = 0;
      this.timer = setInterval(() => this.fill(), 50);
    }
    if (this.audio) await (on ? this.audio.resume() : this.audio.suspend());
    this.hearing = on; this.dispatchEvent(new Event('sound'));
  }
  fill() {
    if (document.hidden) this.advance();                    // music goes on in a background tab
    this.state = this.read(); const a = this.audio; if (!this.hearing || a.state !== 'running') return;
    if (this.next < a.currentTime) this.next = a.currentTime + .06;
    // Headphone levels are close to silent on computer speakers, so the page uses a gentler volume curve than the player.
    this.gain.gain.value = 10 ** (-.65 * this.state.volDb / 20) * 1.25;
    if (this.state.seq !== this.have) this.fetch();
    while (this.next < a.currentTime + .34) {
      const n = this.block, m = this.m; m._emu_audio_fill(this.buf, n, 48000);
      const b = a.createBuffer(2, n, 48000), l = b.getChannelData(0), r = b.getChannelData(1), h = m.HEAPF32, o = this.buf >> 2;
      for (let i = 0; i < n; i++) { l[i] = h[o + 2 * i]; r[i] = h[o + 2 * i + 1]; }
      const s = a.createBufferSource(); s.buffer = b; s.connect(this.gain); s.start(this.next); this.next += n / 48000;
    }
  }
  /** Gets the recording that is playing, decodes it, and hands it to the firmware's audio code. */
  async fetch() {
    const { seq, title, customTrack } = this.state; this.have = seq; if (!title) return;
    try {
      let b = customTrack ? this.own : this.cache?.title === title ? this.cache.b : null;
      if (!b) { const u = MUSIC[title] ?? PODCASTS[title]; if (!u) return; const f = await fetch(new URL(u, document.baseURI)); if (!f.ok) throw new Error(f.status); b = await this.audio.decodeAudioData(await f.arrayBuffer()); this.cache = { title, b }; }
      if (this.read().seq !== seq) return; this.give(b, seq);
    } catch (e) { this.log(`Couldn't load the sound for ${title}`); console.warn(e); }
  }
  give(b, seq) {
    const m = this.m, n = b.length, l = b.getChannelData(0), r = b.getChannelData(Math.min(1, b.numberOfChannels - 1)), old = this.pcm, p = this.pcm = m._malloc(n * 4), h = m.HEAP16, o = p >> 1;
    for (let i = 0; i < n; i++) { h[o + 2 * i] = Math.max(-1, Math.min(1, l[i])) * 32767; h[o + 2 * i + 1] = Math.max(-1, Math.min(1, r[i])) * 32767; }
    m._emu_set_pcm(p, n, seq); if (old) m._free(old);
  }
  async load(f) {
    await this.sound(true); this.own = await this.audio.decodeAudioData(await f.arrayBuffer());
    const name = f.name.replace(/\.[^.]+$/, ''), cut = name.indexOf(' - ');
    this.m.ccall('emu_set_custom_track', null, ['string', 'string', 'string', 'number', 'number'],
      [cut > 0 ? name.slice(cut + 3) : name, cut > 0 ? name.slice(0, cut) : 'Your file', 'From this computer', this.own.duration * 1000, 48000]);
    this.state = this.read(); this.log('Loaded your file. It stays in this browser');
  }
  eq(band, gain) { this.m._emu_set_eq_band(band, gain); }
  preset(p) { this.m._emu_set_eq_preset(p); }
  presets() { return Array.from({ length: 7 }, (_, i) => this.m.UTF8ToString(this.m._emu_eq_preset_name(i))); }
  headphones(on) { this.m._emu_set_headphones(on ? 1 : 0); }
  usb(on) { this.m._emu_set_usb(on ? 1 : 0); }
  scene(i) { this.m._emu_trigger_scenario(i); }
}
