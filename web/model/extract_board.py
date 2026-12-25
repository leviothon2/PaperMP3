"""Reads parts, pads, connections and copper tracks of the V2 mainboard from the EasyEDA project, for the board page.
Usage: extract_board.py "PaperMP3 V2.epro2" ../src/board-data.json. Millimetres, origin at the board's centre. No personal data is kept."""
import sys, json, math, zipfile, collections
PCB = '936438e5021bb571'; mm = .0254
z = zipfile.ZipFile(sys.argv[1]); text = z.read(next(n for n in z.namelist() if n.endswith('.epru'))).decode('utf8'); docs, cur = {}, None
for l in text.split('\n'):
    h, _, b = l.rstrip('|').partition('||')
    if not h: continue
    h = json.loads(h); b = json.loads(b) if b else None
    if h['type'] == 'DOCHEAD': cur = docs.setdefault(b['uuid'], [])
    elif b: cur.append((h, b))
P = docs[PCB]; comp = {h['id']: dict(b, a={}) for h, b in P if h['type'] == 'COMPONENT'}
for h, b in P:
    if h['type'] == 'ATTR' and b.get('parentId') in comp: comp[b['parentId']]['a'][b['key']] = b['value']
net = collections.defaultdict(dict)
for h, b in P:
    if h['type'] == 'PAD_NET': _, c, num, pid = json.loads(h['id']); net[c][pid] = b.get('padNet') or ''
r = lambda v: round(v, 2); X, Y = 20, 32.5; parts, tracks, vias = {}, collections.defaultdict(list), collections.defaultdict(list)
for i, c in comp.items():
    pads = []; A = math.radians(c['angle'])
    for h, b in docs.get(c['a']['Footprint'], []):
        if h['type'] != 'PAD': continue
        x, y = b['centerX'] * mm, b['centerY'] * mm * (-1 if c['layerId'] == 2 else 1); d = b['defaultPad']; w = min(d.get('width', 20), d.get('height', 20)) * mm
        pads.append([b['num'], net[i].get(h['id'], ''), r(c['x'] * mm + x * math.cos(A) - y * math.sin(A) - X), r(c['y'] * mm + x * math.sin(A) + y * math.cos(A) - Y), r(w)])
    parts[c['a']['Designator']] = [r(c['x'] * mm - X), r(c['y'] * mm - Y), 1 if c['layerId'] == 2 else 0, pads]
L = {1: 0, 15: 1, 16: 2, 2: 3}                                                    # front, two inner layers, back
for h, b in P:
    if h['type'] == 'LINE' and b.get('netName') and b['layerId'] in L: tracks[b['netName']].append([L[b['layerId']]] + [r(v * mm - o) for v, o in ((b['startX'], X), (b['startY'], Y), (b['endX'], X), (b['endY'], Y))] + [r(b['width'] * mm)])
    if h['type'] == 'VIA' and b.get('netName'): vias[b['netName']].append([r(b['centerX'] * mm - X), r(b['centerY'] * mm - Y)])
json.dump({'parts': parts, 'tracks': tracks, 'vias': vias}, open(sys.argv[2], 'w'), separators=(',', ':'), ensure_ascii=False)
print(len(parts), 'parts', sum(map(len, tracks.values())), 'tracks', sum(map(len, vias.values())), 'vias')
