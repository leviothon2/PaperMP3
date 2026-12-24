// The tuning panel, in the preview and with "npm run dev": change the look, then copy the settings into site.config.json.
export function tune(config, defaults, device, apply, shot) {
  const KEY = 'papermp3-site', box = document.createElement('details'); box.id = 'tune';
  box.innerHTML = '<summary>Tune this page</summary><div class="in"></div>'; const at = box.lastChild; document.body.append(box);
  const save = () => { try { localStorage.setItem(KEY, JSON.stringify(config)); } catch { /* private window */ } }, get = (p) => p.reduce((o, k) => o[k], config);
  const put = (p, v) => { get(p.slice(0, -1))[p.at(-1)] = v; apply(); save(); };
  const row = (name, p, o) => {
    const l = document.createElement('label'), i = document.createElement('input'), out = document.createElement('output'); l.append(name, i, out);
    if (o) { Object.assign(i, { type: 'range', min: o[0], max: o[1], step: o[2] }); } else i.type = 'color';
    const show = () => { i.value = get(p); out.value = o ? (+get(p)).toFixed(o[2] < 1 ? 2 : 0) : ''; i.style.setProperty('--v', `${(i.value - i.min) / (i.max - i.min) * 100}%`); }; show(); l.show = show;
    i.oninput = () => { put(p, o ? +i.value : i.value); show(); }; return l;
  };
  const head = (t) => Object.assign(document.createElement('h3'), { textContent: t });
  function draw() {
    const s = shot(); at.replaceChildren(
      head('Colours'), ...[['Case', 'shell'], ['Buttons', 'buttons'], ['Subframe', 'subframe'], ['Light pages', 'paper'], ['Dark pages', 'board'], ['Accent', 'accent']].map(([n, k]) => row(n, ['colours', k])),
      head('Light'), row('Room', ['light', 'room'], [0, 2.5, .05]), row('Key light', ['light', 'key'], [0, 5, .1]), row('Exposure', ['light', 'exposure'], [.4, 2, .05]),
      head(`Camera in “${s}”`), row('Turn', ['shots', s, 'turn'], [-180, 220, 1]), row('Tilt', ['shots', s, 'tilt'], [-60, 80, 1]), row('Distance', ['shots', s, 'distance'], [90, 500, 1]), row('Sideways', ['shots', s, 'x'], [-.4, .4, .01]), row('Up', ['shots', s, 'y'], [-.4, .4, .01]),
      head('Taking apart'), row('Spread', ['explode', 'spread'], [.4, 1.8, .05]), head('Text'), acts());
  }
  function acts() {
    const d = document.createElement('div'), b = (t, f) => { const e = Object.assign(document.createElement('button'), { type: 'button', textContent: t }); e.onclick = () => f(e); return e; }, r = document.createElement('div'); r.className = 'row';
    const text = JSON.stringify(config, null, 2);
    d.append(b(box.edit ? 'Stop editing text' : 'Edit text on the page', () => { box.edit = !box.edit; document.querySelectorAll('[data-t]').forEach((e) => { e.contentEditable = box.edit; e.oninput = () => { config.text[e.dataset.t] = e.textContent; save(); }; }); draw(); }), r,
      Object.assign(document.createElement('p'), { textContent: 'Copy the settings and send them to Claude, or save them as web/site.config.json.' }));
    r.append(b('Copy settings', async (e) => { try { await navigator.clipboard.writeText(JSON.stringify(config, null, 2)); e.textContent = 'Copied'; } catch { const a = Object.assign(document.createElement('textarea'), { value: text, rows: 6 }); d.append(a); a.select(); } }), b('Reset', () => { try { localStorage.removeItem(KEY); } catch { /* private window */ } location.reload(); }));
    return d;
  }
  draw(); return { draw };
}
export function saved(config) {
  try { const s = JSON.parse(localStorage.getItem('papermp3-site')); if (s) for (const k in config) for (const j in s[k] ?? {}) config[k][j] = typeof s[k][j] === 'object' ? { ...config[k][j], ...s[k][j] } : s[k][j]; } catch { /* nothing saved */ }
}
