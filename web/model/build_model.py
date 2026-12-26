"""Builds the PaperMP3 V2 assembly for the website from the STEP files.

World frame: millimetres, x right, y up, z towards the viewer, origin at the centre of the PCB, z = 0 on its back.
The case parts are placed by their own screw holes; parts with no CAD (battery, microSD, screws, inserts, magnets,
standoffs, headphone jack, USB-C port, display connector and volume caps) are modelled here from datasheets, the
assembly guide and photos. Usage: build_model.py out.glb"""
import sys, math, collections
import numpy as np, trimesh
from PIL import Image
from OCP.STEPCAFControl import STEPCAFControl_Reader
from OCP.TDocStd import TDocStd_Document
from OCP.TCollection import TCollection_ExtendedString
from OCP.XCAFDoc import XCAFDoc_DocumentTool, XCAFDoc_ColorType
from OCP.TDF import TDF_Label
from OCP.collections import Sequence_TDF_Label
from OCP.TDataStd import TDataStd_Name
from OCP.TopExp import TopExp_Explorer
from OCP.TopAbs import TopAbs_FACE, TopAbs_SOLID, TopAbs_WIRE, TopAbs_REVERSED
from OCP.TopoDS import TopoDS
from OCP.TopLoc import TopLoc_Location
from OCP.BRepMesh import BRepMesh_IncrementalMesh
from OCP.BRep import BRep_Tool
from OCP.BRepLib import BRepLib_ToolTriangulatedShape
from OCP.BRepTools import BRepTools
from OCP.BRepAdaptor import BRepAdaptor_Surface
from OCP.GeomAbs import GeomAbs_Plane
from OCP.Quantity import Quantity_Color
from OCP.Bnd import Bnd_Box
from OCP.BRepBndLib import BRepBndLib
from OCP.gp import gp_Pnt, gp_Dir, gp_Ax2, gp_Vec, gp_Trsf, gp_Circ
from OCP.BRepPrimAPI import BRepPrimAPI_MakeBox, BRepPrimAPI_MakeCylinder, BRepPrimAPI_MakeCone, BRepPrimAPI_MakePrism
from OCP.BRepAlgoAPI import BRepAlgoAPI_Cut, BRepAlgoAPI_Fuse
from OCP.BRepFilletAPI import BRepFilletAPI_MakeFillet, BRepFilletAPI_MakeChamfer
from OCP.BRepBuilderAPI import BRepBuilderAPI_MakeFace, BRepBuilderAPI_Transform, BRepBuilderAPI_MakePolygon
from OCP.TopAbs import TopAbs_EDGE

# ---------------------------------------------------------------- materials (sRGB hex, roughness, metalness)
MAT = {
    'shell': ('#8d9095', .62, 0), 'subframe': ('#e9e7e2', .62, 0), 'cover': ('#8d9095', .62, 0), 'button': ('#f1f0ec', .55, 0),
    'steel': ('#c2c5c9', .5, 1), 'nickel': ('#cfcdc6', .46, 1), 'magnet': ('#d9d7d0', .2, 1), 'brass': ('#c79a48', .48, 1), 'gold': ('#d9aa4c', .42, 1),
    'rocker': ('#c4c5c1', .5, 1), 'rocker_cap': ('#cfcfca', .62, 1), 'black_steel': ('#1d1e20', .55, .85), 'black': ('#17181a', .55, 0), 'chip': ('#1b1c1f', .7, 0), 'red': ('#b3261e', .5, 0),
    'fr4': ('#14161a', .7, 0), 'fr4_gold': ('#a98a4e', .6, 0), 'ivory': ('#e9e4d6', .5, 0), 'ceramic': ('#a5825c', .6, 0), 'tin': ('#d4d6d8', .3, 1),
    'glass': ('#e8e8e4', .5, 0), 'paper': ('#dcdcd6', .8, 0), 'polyimide': ('#b87a22', .4, .1), 'sd': ('#1b1c20', .5, 0), 'sd_red': ('#c8372d', .5, 0),
    'battery': ('#bfc2c6', .46, 1), 'battery_cap': ('#1c1d20', .55, 0), 'label': ('#eef0f1', .6, 0),
}
def lin(h):
    c = [int(h[i:i+2], 16) / 255 for i in (1, 3, 5)]
    return [x / 12.92 if x <= .04045 else ((x + .055) / 1.055) ** 2.4 for x in c]
_mats = {}
def material(name):
    if name not in _mats:
        h, r, m = MAT[name]
        _mats[name] = trimesh.visual.material.PBRMaterial(name=name, baseColorFactor=[int(round(255 * v)) for v in lin(h)] + [255], roughnessFactor=r, metallicFactor=m)
    return _mats[name]

# ---------------------------------------------------------------- STEP helpers
def load(f):
    d = TDocStd_Document(TCollection_ExtendedString('x')); r = STEPCAFControl_Reader(); r.SetColorMode(True); r.SetNameMode(True)
    r.ReadFile(f); r.Transfer(d)
    st = XCAFDoc_DocumentTool.ShapeTool_s(d.Main()); ct = XCAFDoc_DocumentTool.ColorTool_s(d.Main())
    s = Sequence_TDF_Label(); st.GetFreeShapes(s)
    return d, st, ct, [s.Value(i) for i in range(1, s.Length() + 1)]
def name(l):
    a = TDataStd_Name(); return a.Get().ToExtString() if l.FindAttribute(TDataStd_Name.GetID_s(), a) else ''
def each(sh, t):
    e = TopExp_Explorer(sh, t)
    while e.More(): yield e.Current(); e.Next()
def bbox(sh):
    b = Bnd_Box(); BRepBndLib.AddOptimal_s(sh, b, False, False); p, q = b.CornerMin(), b.CornerMax()
    return np.array([p.X(), p.Y(), p.Z(), q.X(), q.Y(), q.Z()])
def quick(sh):
    b = Bnd_Box(); BRepBndLib.Add_s(sh, b); p, q = b.CornerMin(), b.CornerMax()
    return np.array([p.X(), p.Y(), p.Z(), q.X(), q.Y(), q.Z()])
def mesh(sh, lindef=.02, ang=.15, faces=None):
    """Triangles with the exact surface normals, so curvature-continuous blends shade as designed."""
    BRepMesh_IncrementalMesh(sh, lindef, False, ang, True)
    V, N, F, o = [], [], [], 0
    for c in (faces if faces is not None else each(sh, TopAbs_FACE)):
        f = TopoDS.Face(c); loc = TopLoc_Location(); t = BRep_Tool.Triangulation_s(f, loc)
        if t is None: continue
        BRepLib_ToolTriangulatedShape.ComputeNormals_s(f, t)
        T = loc.Transformation(); rev = f.Orientation() == TopAbs_REVERSED; s = -1 if rev else 1
        for i in range(1, t.NbNodes() + 1):
            p = t.Node(i).Transformed(T); n = t.Normal(i).Transformed(T); V.append((p.X(), p.Y(), p.Z())); N.append((n.X() * s, n.Y() * s, n.Z() * s))
        for i in range(1, t.NbTriangles() + 1):
            a, b, c3 = t.Triangle(i).Get(); F.append((o + a - 1, o + c3 - 1, o + b - 1) if rev else (o + a - 1, o + b - 1, o + c3 - 1))
        o += t.NbNodes()
    return np.array(V, float).reshape(-1, 3), np.array(N, float).reshape(-1, 3), np.array(F, int).reshape(-1, 3)

# ---------------------------------------------------------------- scene
scene = trimesh.Scene(); scene.graph.base_frame = 'PaperMP3'
count = collections.Counter(); pool = collections.defaultdict(list); tris = 0
def put(part, V, N, F, mat, M=None, uv=None, image=None):
    """Adds triangles to the named part. The website moves parts by the name before the first '|'."""
    global tris
    if len(F) == 0: return
    if M is not None:
        V = V @ M[:3, :3].T + M[:3, 3]; N = N @ M[:3, :3].T
        if np.linalg.det(M[:3, :3]) < 0: F = F[:, ::-1]
    pool[(part, mat if image is None else image[0])].append((V, N, F, np.zeros((len(V), 2)) if uv is None else uv, image)); tris += len(F); count[part] += 1
def solid(part, sh, mat, M=None, lindef=.02, ang=.2): put(part, *mesh(sh, lindef, ang), mat, M)
def mat4(rows, t):
    M = np.eye(4); M[:3, :3] = rows; M[:3, 3] = t; return M

# ---------------------------------------------------------------- primitives
P = gp_Pnt
def box(x0, y0, z0, x1, y1, z1, r=0, axis=None):
    s = BRepPrimAPI_MakeBox(P(x0, y0, z0), P(x1, y1, z1)).Shape()
    if r:
        f = BRepFilletAPI_MakeFillet(s)
        for e in each(s, TopAbs_EDGE):
            b = bbox(e); d = b[3:] - b[:3]
            if axis is None or d['xyz'.index(axis)] > .5 * (x1 - x0, y1 - y0, z1 - z0)['xyz'.index(axis)] and d.sum() - d['xyz'.index(axis)] < .01: f.Add(r, TopoDS.Edge(e))
        s = f.Shape()
    return s
AX = {'x': (1, 0, 0), 'y': (0, 1, 0), 'z': (0, 0, 1), '-x': (-1, 0, 0), '-y': (0, -1, 0), '-z': (0, 0, -1)}
def cyl(c, ax, d, h): return BRepPrimAPI_MakeCylinder(gp_Ax2(P(*c), gp_Dir(*AX[ax])), d / 2, h).Shape()
def cone(c, ax, d1, d2, h): return BRepPrimAPI_MakeCone(gp_Ax2(P(*c), gp_Dir(*AX[ax])), d1 / 2, d2 / 2, h).Shape()
def cut(a, *bs):
    for b in bs: a = BRepAlgoAPI_Cut(a, b).Shape()
    return a
def fuse(a, *bs):
    for b in bs: a = BRepAlgoAPI_Fuse(a, b).Shape()
    return a
def off(c, ax, d): return tuple(c[i] + AX[ax][i] * d for i in range(3))
def torx(c, ax, depth, A=1.75, B=1.27):
    """six-lobe recess cutter starting at c going along ax; A and B are the T6 point-to-point sizes of ISO 10664"""
    n = np.array(AX[ax]); u = np.array([0, 0, 1.]) if abs(n[2]) < .5 else np.array([1., 0, 0]); v = np.cross(n, u)
    pg = BRepBuilderAPI_MakePolygon()
    for k in range(60):
        a = math.pi / 30 * k; r = (A + B) / 4 + (A - B) / 4 * math.cos(6 * a); q = np.array(c) + r * (math.cos(a) * u + math.sin(a) * v); pg.Add(P(*q))
    pg.Close(); return BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(pg.Wire()).Shape(), gp_Vec(*(n * depth))).Shape()

# M2 screws: c = centre of the head's outer face, ax = direction the screw points
def flat_screw(part, c, ax, length=4):
    s = fuse(cyl(c, ax, 3.9, .7), cyl(off(c, ax, .7), ax, 1.9, length)); solid(part, cut(s, torx(off(c, ax, -.05), ax, .6)), 'black_steel', lindef=.01)
def csk_screw(part, c, ax, length=5):
    s = fuse(cyl(c, ax, 3.8, .2), cone(off(c, ax, .2), ax, 3.8, 1.9, .95), cyl(off(c, ax, 1.1), ax, 1.9, length - 1.1)); solid(part, cut(s, torx(off(c, ax, -.05), ax, .75)), 'black_steel', lindef=.01)
def insert(part, c, ax, h=1.9):
    s = cut(cyl(c, ax, 3.2, h), cyl(off(c, ax, -.1), ax, 1.9, h + .2)); solid(part, s, 'brass', lindef=.01)
    for k in range(3): solid(part, cut(cyl(off(c, ax, .25 + k * .55), ax, 3.34, .3), cyl(off(c, ax, .2 + k * .55), ax, 3.1, .4)), 'brass', lindef=.02)

# ================================================================ case
Z0 = 2.5                                                  # shell z -> world z (inner face against the front of the PCB)
SHELL = mat4(np.eye(3), (-83.5, -22.975, Z0))
SUB = mat4([[-1, 0, 0], [0, 1, 0], [0, 0, -1]], (140.925, -20.905, Z0 - 5.25))   # turned over: its bay faces the back
COVER = mat4(np.eye(3), (-200.925, -20.905, -13.5 + Z0))
def at(M, *p): return tuple(M[:3, :3] @ np.array(p, float) + M[:3, 3])
doc, st, ct, labels = load('src/case.step'); L = {name(l): st.GetShape_s(l) for l in labels}
put('shell', *mesh(L['Part 2'], .012, .09), 'shell', SHELL)
put('subframe', *mesh(L['Part 3'], .02, .14), 'subframe', SUB)
put('cover', *mesh(L['Part 5'], .012, .09), 'cover', COVER)
BZ = -.3 - .52 + Z0                                       # button flange against the shell's inner step
for n, part, cx in (('Left', 'btn_left', None), ('Part 9', 'btn_center', None), ('Right', 'btn_right', None)):
    b = bbox(L[n]); c = (b[:3] + b[3:]) / 2
    tx = {'btn_left': (66.02 + 77.2) / 2, 'btn_center': 83.5, 'btn_right': (89.8 + 100.98) / 2}[part]
    # centre each cap in its own hole of the shell
    put(part, *mesh(L[n], .01, .12), 'button', mat4(np.eye(3), (tx - 83.5 - c[0], 5.2 - 22.975 - c[1], BZ)))
print('shell window and button holes:')
for f in each(L['Part 2'], TopAbs_FACE):
    a = BRepAdaptor_Surface(TopoDS.Face(f))
    if a.GetType() == GeomAbs_Plane and abs(bbox(f)[2] - 1.5) < .01 and abs(bbox(f)[5] - 1.5) < .01:
        for w in each(f, TopAbs_WIRE): print('  ', bbox(w)[[0, 1, 3, 4]].round(2) - np.array([83.5, 22.975, 83.5, 22.975]))

# ================================================================ main board
doc2, st2, ct2, lab2 = load('src/pcb.step'); comps = Sequence_TDF_Label(); st2.GetComponents_s(lab2[0], comps)
PCB = mat4(np.eye(3), (-20, -32.5, 0))
def plate(sh, M, part, tex_top, tex_bot, size, edge, zt, zb, min_hole=2.0):
    """Board outline and the holes big enough to see, extruded; artwork as textures."""
    face = max((f for f in each(sh, TopAbs_FACE) if BRepAdaptor_Surface(TopoDS.Face(f)).GetType() == GeomAbs_Plane and abs(bbox(f)[2] - zt) < .02 and abs(bbox(f)[5] - zt) < .02),
               key=lambda f: np.prod((bbox(f)[3:] - bbox(f)[:3])[:2]))
    outer = BRepTools.OuterWire_s(TopoDS.Face(face)); mk = BRepBuilderAPI_MakeFace(outer, True)
    s = BRepPrimAPI_MakePrism(mk.Face(), gp_Vec(0, 0, zb - zt)).Shape()
    for w in each(face, TopAbs_WIRE):
        if w.IsSame(outer): continue
        b = bbox(w)
        if max(b[3] - b[0], b[4] - b[1]) >= min_hole:
            s = cut(s, BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(TopoDS.Wire(w), True).Face(), gp_Vec(0, 0, zb - zt)).Shape())
    side = []
    for f in each(s, TopAbs_FACE):
        b = bbox(f); flat = abs(b[5] - b[2]) < .001
        if not flat: side.append(f); continue
        V, N, F = mesh(s, .02, .15, [f]); top = abs(b[2] - zt) < .02
        u = V[:, 0] / size[0]; v = V[:, 1] / size[1]
        uv = np.stack([u if top else 1 - u, v], 1)
        put(part, V, N, F, None, M, uv, ('board_top' if top else 'board_bottom', tex_top if top else tex_bot, .5, .05) if part == 'pcb' else (f'{part}_{"a" if top else "b"}', tex_top if top else tex_bot, .5, .2))
    put(part, *mesh(s, .02, .15, side), edge, M)
top = Image.open('v2_top.png').convert('RGB'); bot = Image.open('v2_bottom.png').convert('RGB')
a = np.array(bot); a[2040:2420, 290:660] = np.median(a[2430:2470, 300:640].reshape(-1, 3), 0); bot = Image.fromarray(a)   # no logo on the website model
plate(st2.GetShape_s(comps.Value(1)), PCB, 'pcb', top, bot, (40, 65), 'fr4', 1.59, 0)
def pick(d0, b, size, area):
    """Material of one face. b = its box in the part's own axes, size = the part's size, area = biggest side of the face."""
    c = [(b[i] + b[i + 3]) / 2 for i in range(3)]
    if d0[0] in 'CR' and d0[1:].isdigit() or d0 in ('L1', 'L2'):
        ax = 0 if size[0] >= size[1] else 1
        if abs(c[ax]) > .27 * size[ax]: return 'tin'
        return 'ceramic' if d0[0] == 'C' else 'chip'
    if d0 == 'X1': return 'gold'
    if d0 == 'SDCARD': return 'steel'
    if d0.startswith('SW'): return 'steel'
    if d0 == 'BOOT': return 'chip' if abs(c[0]) < 1.1 and abs(c[1]) < 1.1 and max(c[2], 0) > 1.4 else 'steel'
    if d0.startswith('VOL'): return 'chip'
    out = max(abs(c[0]) / (size[0] / 2), abs(c[1]) / (size[1] / 2))
    if d0 in ('MCU', 'U3', 'Q1', 'LDO', 'D1', 'D2', 'D3') and out > .8 and area < 1.6: return 'tin'
    return 'chip'
groups = collections.defaultdict(list)
for k in range(2, comps.Length() + 1):
    C = comps.Value(k); R = TDF_Label(); st2.GetReferredShape_s(C, R); cn = name(R); sh = st2.GetShape_s(C)
    if cn.startswith(('TopCopper', 'BottomCopper', 'TopSilk', 'BottomSilk', 'TopFpc', 'BottomFpc')) or 'HDR-TH' in cn or 'tp_small' in cn: continue
    d0 = cn.split('~')[0]
    if d0 in ('NC', 'THERM'): continue                      # not fitted
    small = d0[0] in 'CR' and d0[1:].isdigit()
    tol = (.05, .9) if small else (.03, .45); BRepMesh_IncrementalMesh(sh, tol[0], False, tol[1], True)
    per = collections.defaultdict(list)
    ref = st2.GetShape_s(R); rb = quick(ref); size = rb[3:] - rb[:3]; ctr = np.tile([(rb[0] + rb[3]) / 2, (rb[1] + rb[4]) / 2, 0], 2)
    for s, s0 in zip(each(sh, TopAbs_SOLID), each(ref, TopAbs_SOLID)):
        for f, f0 in zip(each(s, TopAbs_FACE), each(s0, TopAbs_FACE)):
            bf = quick(f0); per[pick(d0, bf - ctr, size, max(bf[3:] - bf[:3]))].append(f)
    for m, fs in per.items():
        V, N, F = mesh(sh, *tol, fs)
        groups[('pcb', m)].append((V, N, F))
for (part, m), g in groups.items():
    V = np.concatenate([x[0] for x in g]); N = np.concatenate([x[1] for x in g]); o = np.cumsum([0] + [len(x[0]) for x in g[:-1]]); F = np.concatenate([x[2] + i for x, i in zip(g, o)])
    put(part, V, N, F, m, PCB)

# connectors missing from the board model
def B(x, y, z): return (x - 20, y - 32.5, z)
# headphone jack PJ-3401 (datasheet: 9.5 x 12.1 x 5.8, barrel 6 x 2.6, axis 3.3 above the board). Its pins sit 1.8 and 11.7 behind the
# front face, which puts that face level with the edge of the board.
x, y = -12.0, 32.54
solid('pcb', cut(fuse(box(x - 4.75, y - 12.1, -5.8, x + 4.75, y, 0, .25), cyl((x, y - .1, -3.3), 'y', 6, 2.7)), cyl((x, y - 11.5, -3.3), 'y', 3.6, 15)), 'black', lindef=.01)
solid('pcb', cut(box(x - 4.85, y - 10.2, -5.92, x + 4.85, y - .6, -.8, .2), box(x - 4.72, y - 11, -5.78, x + 4.72, y, 0)), 'nickel')
# USB-C TYPEC-701-ARP16X7 (sealed, red gasket). The gasket ends just short of the ledge inside the shell, at 34.72.
x, zc, y1 = 11.5, -2.275, 34.2
shell_o = box(x - 4.47, y1 - 6.8, zc - 1.63, x + 4.47, y1, zc + 1.63, 1.6, 'y'); shell_i = box(x - 4.17, y1 - 6.2, zc - 1.3, x + 4.17, y1 + 1, zc + 1.3, 1.28, 'y')
solid('pcb', cut(shell_o, shell_i), 'nickel', lindef=.01); solid('pcb', box(x - 3.35, y1 - 6.3, zc - .35, x + 3.35, y1 - .9, zc + .35, .1), 'black')
for i in range(12): solid('pcb', box(x - 2.85 + i * .5, y1 - 4.6, zc - .38, x - 2.6 + i * .5, y1 - 1.1, zc + .38), 'gold')
solid('pcb', cut(box(x - 4.75, y1 - 1.3, zc - 1.9, x + 4.75, y1 + .1, zc + 1.9, 1.85, 'y'), box(x - 4.46, y1 - 2, zc - 1.62, x + 4.46, y1 + 1, zc + 1.62, 1.6, 'y')), 'red')
for dx, w in [(d, .6) for d in (-3.28, -2.43, 2.43, 3.28)] + [(-1.75 + i * .5, .26) for i in range(8)]: solid('pcb', box(x + dx - w / 2, 26.8, -.22, x + dx + w / 2, y1 - 6.6, -.02), 'tin')
for dx, y in ((-4.7, 27.35), (4.7, 27.35), (-4.49, 31.17), (4.49, 31.17)): solid('pcb', box(x + dx - .2, y - .7, zc, x + dx + .2, y + .7, 0), 'nickel')
# display connector, 24 pins at 0.5 mm. The pins and side tabs follow the pads; the body and the black latch are measured from a photo.
x = -.03; pins = [x - 5.75 + i * .5 for i in range(24)]
body = fuse(box(x - 6.95, -1.45, -1.9, x + 6.95, .75, 0), box(x - 6.95, .7, -.4, x + 6.95, 1.8, 0), *[box(x + a, b, -1.9, x + c, d, 0) for a, b, c, d in ((-7.5, -1.85, -6.9, 1.95), (6.9, -1.85, 7.5, 1.95), (-7.5, -1.85, -6.3, -1.4), (6.3, -1.85, 7.5, -1.4))])
solid('pcb', cut(body, box(x - 6.35, -3, -1.2, x + 6.35, 1.25, -.8)), 'ivory')
solid('pcb', cut(box(x - 6.85, .8, -1.75, x + 6.85, 2.9, -1.2, .12, 'x'), *[box(p - .14, .5, -3, p + .14, 1.9, 0) for p in pins]), 'black')
for p in pins: solid('pcb', box(p - .1, .7, -1.3, p + .1, 2.0, -.75), 'tin'); solid('pcb', box(p - .1, 1.8, -.75, p + .1, 2.0, 0), 'tin'); solid('pcb', box(p - .1, 1.9, -.2, p + .1, 3.0, 0), 'tin')
for a, b in ((-8.4, -7.5), (7.5, 8.35)): solid('pcb', box(x + a, -1.4, -.3, x + b, 1.1, 0), 'tin')

def export():
    for (part, mat), g in pool.items():
        o = np.cumsum([0] + [len(x[0]) for x in g[:-1]])
        m = trimesh.Trimesh(np.concatenate([x[0] for x in g]), np.concatenate([x[2] + k for x, k in zip(g, o)]), vertex_normals=np.concatenate([x[1] for x in g]), process=False)
        im = g[0][4]
        mt = material(mat) if im is None else trimesh.visual.material.PBRMaterial(name=im[0], baseColorTexture=im[1], roughnessFactor=im[2], metallicFactor=im[3])
        m.visual = trimesh.visual.TextureVisuals(uv=np.concatenate([x[3] for x in g]) if im else None, material=mt)
        scene.add_geometry(m, geom_name=f'{part}|{mat}', node_name=f'{part}|{mat}')
    scene.export(sys.argv[1]); print('triangles', tris, 'pieces', len(pool), dict(count))

# ================================================================ display
doc3, st3, ct3, lab3 = load('src/display.step'); D = st3.GetShape_s(lab3[0]); ds = list(each(D, TopAbs_SOLID))
XC = 77.8; DY = 34.86; DZ = 2.56 - 26.0
DISP = mat4([[0, 0, -1], [-1, 0, 0], [0, 1, 0]], (-XC, DY, DZ))
for i, s in enumerate(ds):
    if i in (18, 5, 6) or 7 <= i <= 16: continue            # flat ribbon, active area and registration marks: replaced below
    solid('display', s, {0: 'glass', 1: 'paper', 4: 'paper', 17: 'paper'}.get(i, 'glass'), DISP)
c = at(DISP, (8.86 + 35.86) / 2, 26.0, -77.8); print('active area centre', np.round(c, 2))
h = 13.5; V = np.array([[-h, -h, 0], [h, -h, 0], [h, h, 0], [-h, h, 0]]) + np.array([c[0], c[1], c[2] + .012]); N = np.tile([0, 0, 1.], (4, 1)); F = np.array([[0, 1, 2], [0, 2, 3]])
put('display', V, N, F, None, None, np.array([[0, 0], [1, 0], [1, 1], [0, 1]], float), ('screen', Image.new('RGB', (8, 8), '#dcdcd6'), .8, 0))
# the ribbon is drawn by the website (src/ribbon.js), because it bends when the display comes off

# ================================================================ battery board
doc4, st4, ct4, lab4 = load('src/interposer.step'); cp = Sequence_TDF_Label(); st4.GetComponents_s(lab4[0], cp)
IP = mat4([[-1, 0, 0], [0, 0, -1], [0, -1, 0]], (7.185, -31.0, -2.63))
ta = Image.open('ip_top.png').convert('RGB'); tb = Image.open('ip_bottom.png').convert('RGB')
for k in range(1, cp.Length() + 1):
    R = TDF_Label(); st4.GetReferredShape_s(cp.Value(k), R); cn = name(R); sh = st4.GetShape_s(cp.Value(k))
    if cn.startswith('Board'): plate(sh, IP, 'interposer', ta, tb, (20, 6.25), 'fr4_gold', 1.6, 0, 9)
    elif 'TESTPOINT' in cn: solid('interposer', sh, 'gold', IP, .01, .3)
    elif cn.startswith('U4'):
        BRepMesh_IncrementalMesh(sh, .01, False, .3, True); per = collections.defaultdict(list)
        for f in each(sh, TopAbs_FACE):
            b = bbox(f); per['gold' if (b[4] < .02 or b[2] < -1.6 and False) else 'chip'].append(f)
        for m, fs in per.items(): put('interposer', *mesh(sh, .01, .3, fs), m, IP)

# ================================================================ battery (Sony NP-BJ1), microSD, volume caps
bx0, bx1 = at(SUB, 156.55, 0, 0)[0], at(SUB, 125.3, 0, 0)[0]; by0, by1 = -26.0, 13.0; bz0, bz1 = at(SUB, 0, 0, 5.95)[2], at(SUB, 0, 0, .1)[2]
solid('battery', box(bx0, by0 + 1.6, bz0, bx1, by1 - .9, bz1, 2.75, 'y'), 'battery', lindef=.005, ang=.08)
solid('battery', box(bx0 + .03, by0, bz0 + .03, bx1 - .03, by0 + 1.62, bz1 - .03, 1.7, 'y'), 'battery_cap', lindef=.005, ang=.1); solid('battery', box(bx0 + .05, by1 - .92, bz0 + .05, bx1 - .05, by1, bz1 - .05, 2.7, 'y'), 'battery_cap', lindef=.005, ang=.1)
for px in (3.985, -6.2, -9.965): solid('battery', box(px - 1, by0 - .02, -6.68 - 1.3, px + 1, by0 + .1, -6.68 + 1.3), 'gold')
lw, lh = bx1 - bx0 - 5.9, by1 - by0 - 4.6; lx, ly = (bx0 + bx1) / 2, (by0 + by1) / 2 + .3
V = np.array([[lx + lw / 2, ly - lh / 2, 0], [lx - lw / 2, ly - lh / 2, 0], [lx - lw / 2, ly + lh / 2, 0], [lx + lw / 2, ly + lh / 2, 0]]) + np.array([0, 0, bz0 - .02])
put('battery', V, np.tile([0, 0, -1.], (4, 1)), np.array([[0, 1, 2], [0, 2, 3]]), None, None, np.array([[0, 0], [1, 0], [1, 1], [0, 1]], float), ('battery_label', Image.new('RGB', (8, 8), '#eef0f1'), .55, 0))
print('battery', [round(v, 2) for v in (bx0, by0, bz0, bx1, by1, bz1)], 'label', round(lw, 1), round(lh, 1))
x, y, _ = B(4.6, 11.4, 0); sd = box(x, y - 5.5, -1.25, x + 15, y + 5.5, -.5, .35, 'z')
sd = cut(sd, box(x - 1, y + 4.2, -3, x + 6.4, y + 7, 3), box(x + 7.6, y + 4.6, -3, x + 8.4, y + 7, 3)); solid('sd', sd, 'sd'); solid('sd', box(x + 14, y - 5.3, -1.45, x + 14.95, y + 4.4, -1.2, .1), 'sd')
V = np.array([[x + 14, y - 5, 0], [x + 1.2, y - 5, 0], [x + 1.2, y + 3.9, 0], [x + 14, y + 3.9, 0]]) + np.array([0, 0, -1.262])
put('sd', V, np.tile([0, 0, -1.], (4, 1)), np.array([[0, 1, 2], [0, 2, 3]]), None, None, np.array([[0, 0], [0, 1], [1, 1], [1, 0]], float), ('sd_label', Image.new('RGB', (8, 8), '#c8372d'), .5, 0))
# Volume rocker (iPhone 4): one brushed plate with two caps. The shell gives the positions: caps 10 mm apart in 4.6 mm holes, with a
# post between them for the plate's centre hole. The other sizes are scaled from a photo with the 10 mm as reference.
cx, cy, cz = at(SHELL, 104.5, 38, -6.0); T = .5
plate_ = box(cx - T, cy - 6.75, cz - 2.3, cx, cy + 6.75, cz + 2.3); f = BRepFilletAPI_MakeChamfer(plate_)
for e in each(plate_, TopAbs_EDGE):
    b = bbox(e); d = b[3:] - b[:3]
    if d[0] > .4 and d[1] + d[2] < .01: f.Add(.55, TopoDS.Edge(e))
solid('rocker', cut(f.Shape(), cyl((cx - 1, cy, cz), 'x', 2.8, 3)), 'rocker', lindef=.006, ang=.1)
for dy, plus in ((5, 1), (-5, 0)):
    y = cy + dy; r = cyl((cx - .1, y, cz), 'x', 4.0, 1.7); f = BRepFilletAPI_MakeFillet(r)
    for e in each(r, TopAbs_EDGE):
        b = bbox(e)
        if b[3] - b[0] < .01 and b[0] > cx + 1: f.Add(.14, TopoDS.Edge(e))
    r = cut(f.Shape(), box(cx + 1.4, y - .12, cz - 1.2, cx + 3, y + .12, cz + 1.2))
    if plus: r = cut(r, box(cx + 1.4, y - 1.2, cz - .12, cx + 3, y + 1.2, cz + .12))
    solid('rocker', r, 'rocker_cap', lindef=.004, ang=.08)

# ================================================================ screws, standoffs, inserts, magnets
for hx in (66, 101):
    X, Yt, _ = at(SHELL, hx, 11.45, 0); Yb = at(SHELL, 0, -7, 0)[1]
    insert('inserts', (X, Yt, Z0 + 1.0), '-z'); insert('inserts', (X, Yb, Z0 + 1.0), '-z')
    flat_screw('screws_pcb', (X, Yt, -.7), 'z', 3.3)
    s = cut(fuse(cyl((X, Yb, 0), '-z', 3.4, 5), cyl((X, Yb, 0), 'z', 1.9, 3)), cyl((X, Yb, -5.1), 'z', 1.6, 3.5)); solid('standoffs', s, 'brass', lindef=.01)
    csk_screw('screws_back', at(SUB, 140.925 - X, -9.07, 5.75), 'z', 4.6)
for sx, sy in ((122.59, 14.25), (159.26, 13.5)): csk_screw('screws_back', at(SUB, sx, sy, 5.8), 'z', 4.6)
zs = -6 + Z0
insert('inserts_sub', at(SUB, 140.93, 54.35, .75), '-y'); flat_screw('screws_top', at(SHELL, 83.5, 58.75, -6), '-y', 4)
for x_, y_, ax, sx_, sy_ in ((60.3, 8, 'x', 161.85, 5.93), (60.3, 38, 'x', 161.85, 35.92), (106.7, 8, '-x', 120.0, 5.93)):
    insert('inserts_subl' if ax == 'x' else 'inserts_subr', at(SUB, sx_, sy_, .75), 'x' if ax == 'x' else '-x'); flat_screw('screws_left' if ax == 'x' else 'screws_right', at(SHELL, x_, y_, -6), ax, 4)
for mx, my in ((125.0, 37.85), (140.43, 49.35), (156.85, 37.85)): solid('magnets_subframe', cyl(at(SUB, mx, my, 5.6), 'z', 5, 1), 'magnet', lindef=.01)
for mx, my in ((184, -8.5), (184, 12.5), (185, 37.85), (200.925, 49.35), (216.85, 37.85), (217.85, -8.5), (217.85, 12.5)): solid('magnets_cover', cyl(at(COVER, mx, my, .5), 'z', 5, 1), 'magnet', lindef=.01)

export()
