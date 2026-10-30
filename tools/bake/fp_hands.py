"""Original first-person hands and forearms for the viewmodel bakes.

No source hand mesh is used. The weapon's first-person animation graph carries
the arm rig (upperarm / forearm / wrist / finger bones); this module hangs
original geometry on those bone positions so the hands grip each weapon where
the source animation puts them: a dark undersuit sleeve, a neutral grey forearm
plate, and an armoured glove (segmented knuckle plate, plated finger segments)
matching the soldier in soldier.py.
"""
import math

from materials import solid_material

SLEEVE = solid_material((50, 56, 48), spec=0.12)
SLEEVE_DARK = solid_material((36, 40, 36), spec=0.1)
# Armour plates take the player's armour colour: the engine swaps the exact team keys
# (#FF00FF light / #C000C0 mid / #800080 dark), like the soldier sheets.
PLATE_LIGHT = solid_material((255, 0, 255), spec=0.35, key=1)     # upper-sleeve plate
PLATE = solid_material((192, 0, 192), spec=0.4, key=2)            # forearm plate
GLOVE_PLATE = solid_material((128, 0, 128), spec=0.4, key=3)      # knuckle / finger plates
PLATE_EDGE = solid_material((60, 64, 70), spec=0.4)               # grey trim under the plates
GLOVE = solid_material((46, 46, 50), spec=0.18)
CUFF = solid_material((70, 74, 80), spec=0.45)

FINGERS = ('index', 'middle', 'ring', 'pinky')


def _sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def _mul(a, k):
    return (a[0] * k, a[1] * k, a[2] * k)


def _norm(v):
    l = math.sqrt(v[0] ** 2 + v[1] ** 2 + v[2] ** 2) or 1.0
    return (v[0] / l, v[1] / l, v[2] / l)


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def segment_box(p0, p1, width, height, material, up=(0.0, 0.0, 1.0), taper=1.0, extend=0.0, offset=0.0):
    """Box along p0->p1: `width` across, `height` along `up`. taper scales the p1 end.
    `extend` lengthens both ends, `offset` shifts it along `up`."""
    axis = _norm(_sub(p1, p0))
    if abs(_dot(axis, _norm(up))) > 0.95:
        up = (1.0, 0.0, 0.0) if abs(axis[0]) < 0.9 else (0.0, 1.0, 0.0)
    side = _norm(_cross(up, axis))
    upv = _cross(axis, side)
    a = _sub(p0, _mul(axis, extend))
    b = _add(p1, _mul(axis, extend))
    a = _add(a, _mul(upv, offset))
    b = _add(b, _mul(upv, offset))
    hw, hh = width / 2, height / 2
    corners = []
    for end, t in ((a, 1.0), (b, taper)):
        for sy, sz in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            corners.append(_add(_add(end, _mul(side, sy * hw * t)), _mul(upv, sz * hh * t)))
    # faces: (corner indices, normal vector)
    faces = [((0, 3, 2, 1), _mul(axis, -1)), ((4, 5, 6, 7), axis),
             ((0, 1, 5, 4), _mul(upv, -1)), ((2, 3, 7, 6), upv),
             ((1, 2, 6, 5), side), ((3, 0, 4, 7), _mul(side, -1))]
    verts = []
    tris = []
    for idx, n in faces:
        base = len(verts)
        for i in idx:
            c = corners[i]
            verts.append((c[0], c[1], c[2], n[0], n[1], n[2], 0.0, 0.0, 0, -1, 32767))
        tris.append((base, base + 1, base + 2))
        tris.append((base, base + 2, base + 3))
    return dict(vertices=verts, triangles=tris, material=material)


class Rig:
    """Bone positions / orientations of the fp graph for one frame."""

    def __init__(self, cache, graph, clip, index):
        import halo
        self.nodes = cache.graph_nodes(graph)
        self.names = [n['name'] for n in self.nodes]
        self.world = halo.hierarchy(self.nodes, clip.frame(index))

    def has(self, name):
        return name in self.names

    def pos(self, name):
        m = self.world[self.names.index(name)]
        return (m[0][3], m[1][3], m[2][3])

    def axis(self, name, col):
        m = self.world[self.names.index(name)]
        return (m[0][col], m[1][col], m[2][col])


def _finger_names(side, finger):
    """The fp rig spells 'frame l middlelow' without a space; try both."""
    out = []
    for seg in ('low', 'mid', 'tip'):
        cands = ['frame %s %s %s' % (side, finger, seg), 'frame %s %s%s' % (side, finger, seg)]
        out.append(cands)
    return out


def build_hand(rig, side):
    """Original arm for one side ('l' or 'r'); returns a list of parts."""
    parts = []
    wrist = 'frame %s wriste' % side
    fore = 'frame %s forearm' % side
    upper = 'frame %s upperarm' % side
    if not (rig.has(wrist) and rig.has(fore)):
        return parts
    pw, pf = rig.pos(wrist), rig.pos(fore)
    back = rig.axis(wrist, 2)          # wrist local z ~ back of hand
    # finger roots give the palm direction and width
    roots = []
    tips = {}
    for finger in FINGERS + ('thumb',):
        chain = []
        for cands in _finger_names(side, finger):
            name = next((c for c in cands if rig.has(c)), None)
            if name:
                chain.append(name)
        if chain:
            tips[finger] = chain
            if finger != 'thumb':
                roots.append(rig.pos(chain[0]))
    if not roots:
        return parts
    knuckle = _mul(tuple(sum(r[i] for r in roots) for i in range(3)), 1.0 / len(roots))
    palm_len = math.sqrt(sum((knuckle[i] - pw[i]) ** 2 for i in range(3)))
    span = max(math.sqrt(sum((roots[0][i] - roots[-1][i]) ** 2 for i in range(3))), 0.022)
    seg = _sub(pw, pf)
    def along(t):
        return _add(pf, _mul(seg, t))
    # upper arm sleeve with a small light-key shoulder/upper-sleeve plate
    if rig.has(upper):
        pu = rig.pos(upper)
        parts.append(segment_box(pu, pf, 0.040, 0.038, SLEEVE_DARK, up=back, extend=0.002))
        useg = _sub(pf, pu)
        parts.append(segment_box(_add(pu, _mul(useg, 0.25)), _add(pu, _mul(useg, 0.75)), 0.034, 0.006,
                                 PLATE_LIGHT, up=back, taper=0.9, offset=0.021))
    # forearm: undersuit sleeve, a grey trim strip and the bevelled armour plate (mid key)
    parts.append(segment_box(pf, pw, 0.038, 0.034, SLEEVE, up=back, taper=0.8, extend=0.002))
    parts.append(segment_box(along(0.10), along(0.92), 0.040, 0.004, PLATE_EDGE, up=back, taper=0.86, offset=0.016))
    parts.append(segment_box(along(0.14), along(0.88), 0.034, 0.006, PLATE, up=back, taper=0.84, offset=0.0205))
    parts.append(segment_box(along(0.22), along(0.80), 0.022, 0.004, PLATE, up=back, taper=0.84, offset=0.0245))  # raised centre ridge
    # wrist cuff (grey) and palm
    parts.append(segment_box(_add(pw, _mul(_sub(pf, pw), 0.08)), _add(pw, _mul(_sub(knuckle, pw), 0.12)),
                             0.036, 0.030, CUFF, up=back))
    parts.append(segment_box(pw, knuckle, min(span, 0.034) + 0.006, 0.022, GLOVE, up=back, taper=1.05, extend=0.002))
    # knuckle plate on the back of the hand (dark key), bevelled
    # (clamped: an outstretched hand must not stretch the plate into a slab)
    kd = _norm(_sub(knuckle, pw))
    kl = min(palm_len, 0.034)
    kw = min(span, 0.034)
    parts.append(segment_box(_add(pw, _mul(kd, kl * 0.35)), _add(pw, _mul(kd, kl * 0.98)),
                             kw + 0.002, 0.004, PLATE_EDGE, up=back, offset=0.010))
    parts.append(segment_box(_add(pw, _mul(kd, kl * 0.40)), _add(pw, _mul(kd, kl * 0.95)),
                             kw - 0.002, 0.005, GLOVE_PLATE, up=back, taper=0.9, offset=0.0125))
    # fingers: dark glove segments with a small plate on the first segment
    for finger, chain in tips.items():
        thick = 0.0100 if finger == 'thumb' else 0.0078
        pts = [rig.pos(n) for n in chain]
        last = chain[-1]
        pts.append(_add(pts[-1], _mul(rig.axis(last, 0), 0.015 if finger != 'thumb' else 0.017)))
        for i in range(len(pts) - 1):
            up = rig.axis(chain[min(i, len(chain) - 1)], 2)
            parts.append(segment_box(pts[i], pts[i + 1], thick, thick * 0.9, GLOVE, up=up, taper=0.88, extend=0.0015))
            if i == 0:
                parts.append(segment_box(pts[i], pts[i + 1], thick * 0.8, thick * 0.35, GLOVE_PLATE, up=up, taper=0.85,
                                         extend=-0.001, offset=thick * 0.42))
    return parts


def build_hands(cache, graph, clip, index):
    rig = Rig(cache, graph, clip, index)
    return build_hand(rig, 'l') + build_hand(rig, 'r')
