"""A lighter copy of a model for a small picture of it (Battle Play's character select: 50 pixels tall, REG-164).

Edges are collapsed onto one of their two ends, cheapest first (quadric error), on the welded surface in its bind pose: a
point of the light model is a point of the full one, with its joint, normal and texture place. A collapse has to be possible
in every material, part and piece of texture that meets at the point, so no seam opens."""
import heapq
import struct

SURFACE = .5     # how dear lost surface is, against the error of the planes
SEEN = .006      # of the figure's size squared: a part with less surface may go


def _bind(joints, palettes):
    """the place of each palette entry in the bind pose: 9 of the turn and scale, 3 of the place (row vectors)"""
    world = []
    for j in joints:
        parent, _ssc, _fl, *q = struct.unpack_from("<hBB15i", j)
        q = [x / 4096 for x in q]
        t, r, s = q[:3], q[3:12], q[12:]
        m = [r[a * 3 + b] * s[a] for a in range(3) for b in range(3)]
        if 0 <= parent < len(world):
            pm, pt = world[parent]
            t = [sum(t[k] * pm[k * 3 + b] for k in range(3)) + pt[b] for b in range(3)]
            m = [sum(m[a * 3 + k] * pm[k * 3 + b] for k in range(3)) for a in range(3) for b in range(3)]
        world.append((m, t))
    return [world[struct.unpack_from("<H", p, 2)[0]] if p[0] == 0 else ([1, 0, 0, 0, 1, 0, 0, 0, 1], [0, 0, 0]) for p in palettes]


def _sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def lighten(joints, palettes, shift, limbs, keep, limb_verts=64):
    """limbs: [(key, palette index, mixed, [20 B points], [face corners])], key = everything a limb's look depends on.
    Returns the same list for a model with `keep` (0..1) of the triangles drawn."""
    bind = _bind(joints, palettes)
    place, ids = [], {}
    tris = []       # [key, [position id] * 3, [corner] * 3], a corner = (point, palette index, texture place)
    for key, pi, mixed, verts, faces in limbs:
        own = []
        for v in verts:
            x, y, z, p = struct.unpack_from("<3hH", v)
            p = p if mixed else pi
            m, t = bind[p]
            q = [c / (1 << shift) for c in (x, y, z)]
            w = tuple(sum(q[k] * m[k * 3 + b] for k in range(3)) + t[b] for b in range(3))
            i = ids.setdefault(tuple(round(c * 256) for c in w), len(place))
            if i == len(place):
                place.append(w)
            own.append((i, (v, p, v[14:16])))
        for f in faces:
            for t in ((f[0], f[1], f[2]), (f[1], f[3], f[2])) if len(f) == 4 else (f,):
                a = [own[k] for k in t]
                if len({c[0] for c in a}) == 3:
                    tris.append([key, [c[0] for c in a], [c[1] for c in a]])
    size = max(max(p[k] for p in place) - min(p[k] for p in place) for k in range(3))

    quad = [[0.0] * 10 for _ in place]
    at = [set() for _ in place]

    def plane(q, n, d, w):
        a, b, c = n
        for k, v in enumerate((a * a, a * b, a * c, a * d, b * b, b * c, b * d, c * c, c * d, d * d)):
            q[k] += v * w

    # a part (a material on a joint) that is big enough to see never goes below six triangles
    part = [(key, min(c[1] for c in cs)) for key, _p, cs in tris]
    has, area_of = {}, {}
    for n, (_k, p, _c) in enumerate(tris):
        v = _cross(_sub(place[p[1]], place[p[0]]), _sub(place[p[2]], place[p[0]]))
        has[part[n]] = has.get(part[n], 0) + 1
        area_of[part[n]] = area_of.get(part[n], 0) + _dot(v, v) ** .5 / 2
    floor = {g: 6 if area_of[g] > size * size * SEEN else 0 for g in has}

    copies = {}         # (the heads with other eyes lie in the same place: together they count as one)
    for _k, p, _c in tris:
        copies[frozenset(p)] = copies.get(frozenset(p), 0) + 1

    same = [copies[frozenset(p)] for _k, p, _c in tris]

    edges = {}
    for n, (key, p, _c) in enumerate(tris):
        a, b, c = (place[i] for i in p)
        nrm = _cross(_sub(b, a), _sub(c, a))
        area = _dot(nrm, nrm) ** .5
        for i in p:
            at[i].add(n)
        if area < 1e-9:
            continue
        nrm = tuple(x / area for x in nrm)
        area /= copies[frozenset(p)]
        for i in p:
            plane(quad[i], nrm, -_dot(nrm, a), area)
        for k in range(3):
            edges.setdefault((min(p[k], p[k - 1]), max(p[k], p[k - 1])), []).append((key, nrm, area))
    for (i, j), fs in edges.items():
        for key, nrm, area in fs:       # the edge of a part, a material or an open surface keeps its line
            if sum(f[0] == key for f in fs) == 1:
                side = _cross(nrm, _sub(place[j], place[i]))
                ln = _dot(side, side) ** .5
                if ln > 1e-9:
                    side = tuple(x / ln for x in side)
                    for e in (i, j):
                        plane(quad[e], side, -_dot(side, place[i]), area * 2)

    def error(q, p):
        x, y, z = p
        return (q[0] * x * x + 2 * q[1] * x * y + 2 * q[2] * x * z + 2 * q[3] * x + q[4] * y * y + 2 * q[5] * y * z + 2 * q[6] * y +
                q[7] * z * z + 2 * q[8] * z + q[9])

    def look(n, i):
        """the texture piece of triangle n at point i"""
        c = tris[n][2][tris[n][1].index(i)]
        return tris[n][0], c[2]

    def moved(i, j):
        """{triangle: its new corner}, or None: point i cannot go to j"""
        # a point next to both that has no triangle with both: a tube would close (an arm, the neck)
        around = [{q for n in at[e] for q in tris[n][1]} for e in (i, j)]
        if (around[0] & around[1]) - {i, j} - {q for n in at[i] & at[j] for q in tris[n][1]}:
            return None
        there = {}
        for n in sorted(at[i] & at[j]):     # (in order: the heads with other eyes come out the same, and share their memory)
            there.setdefault(look(n, i), tris[n][2][tris[n][1].index(j)])
        out = {}
        for n in at[i] - at[j]:
            c = there.get(look(n, i))
            if c is None or c[1] != tris[n][2][tris[n][1].index(i)][1]:     # each joint keeps its piece
                return None
            p = [place[q] for q in tris[n][1]]
            old = _cross(_sub(p[1], p[0]), _sub(p[2], p[0]))
            p[tris[n][1].index(i)] = place[j]
            new = _cross(_sub(p[1], p[0]), _sub(p[2], p[0]))
            a, b = _dot(old, old), _dot(new, new)
            if b < 1e-12 or (a > 1e-12 and _dot(old, new) < .35 * (a * b) ** .5):
                return None
            out[n] = c
        return out

    def cost(i, j):
        d = _sub(place[i], place[j])
        s = [a + b for a, b in zip(quad[i], quad[j])]
        lost = 0.0          # the surface that goes: the planes of a thin spike say nothing when it shrinks
        for n in at[i]:
            p = tris[n][1]
            for q, sign in ((p, 1), ([j if e == i else e for e in p], -1)):
                v = _cross(_sub(place[q[1]], place[q[0]]), _sub(place[q[2]], place[q[0]]))
                lost += sign * _dot(v, v) ** .5 / same[n]
        return max(0.0, error(s, place[j])) + _dot(d, d) ** 2 / size ** 2 * .01 + lost * lost * SURFACE

    stamp = [0] * len(place)
    heap = []

    def push(i):
        for j in {q for n in at[i] for q in tris[n][1]} - {i}:
            for a, b in ((i, j), (j, i)):
                heapq.heappush(heap, (cost(a, b), a, b, stamp[a], stamp[b]))

    for i in range(len(place)):
        push(i)
    alive = sum(1 / n for n in same)     # the triangles drawn: one of the heads
    goal = alive * keep
    while heap and alive > goal:
        _c, i, j, si, sj = heapq.heappop(heap)
        if stamp[i] != si or stamp[j] != sj or not at[i]:
            continue
        m = moved(i, j)
        if m is None or any(has[part[n]] <= floor[part[n]] for n in at[i] & at[j]):
            continue
        for n in at[i] & at[j]:
            for q in tris[n][1]:
                if q not in (i, j):
                    at[q].discard(n)
            at[j].discard(n)
            has[part[n]] -= 1
            alive -= 1 / same[n]
        for n, c in m.items():
            k = tris[n][1].index(i)
            tris[n][1][k], tris[n][2][k] = j, c
            at[j].add(n)
        at[i] = set()
        quad[j] = [a + b for a, b in zip(quad[i], quad[j])]
        stamp[i] += 1
        stamp[j] += 1
        push(j)

    left = {n for a in at for n in a}
    # two triangles that lie flat to each other are one face of four corners again: a, b, c and b, e, c
    normal, by_edge = {}, {}
    for n in left:
        a, b, c = (place[q] for q in tris[n][1])
        v = _cross(_sub(b, a), _sub(c, a))
        normal[n] = tuple(x / (_dot(v, v) ** .5 or 1) for x in v)
        for k in range(3):
            by_edge.setdefault((tris[n][0], tris[n][2][k][::2], tris[n][2][(k + 1) % 3][::2]), []).append(n)
    pairs = []
    for n in sorted(left):
        for k in range(3):
            for m in by_edge.get((tris[n][0], tris[n][2][(k + 1) % 3][::2], tris[n][2][k][::2]), ()):
                if n < m:
                    pairs.append((-_dot(normal[n], normal[m]), n, m, k))
    faces, used = [], set()
    for d, n, m, k in sorted(pairs):
        if d > -.8 or n in used or m in used:
            continue
        c, b, a = tris[n][2][(k + 1) % 3], tris[n][2][k], tris[n][2][(k + 2) % 3]
        # triangle n is b, c, a = a, b, c; m has the edge c, b and e
        e = next(x for x in tris[m][2] if x[::2] not in (b[::2], c[::2]))
        faces.append((tris[n][0], [a, b, c, e]))
        used |= {n, m}
    faces += [(tris[n][0], tris[n][2]) for n in sorted(left - used)]

    # back to limbs: one joint alone when it has enough faces, else with the others in a limb of more matrices
    groups = {}
    for key, cs in faces:
        p = {c[1] for c in cs}
        groups.setdefault((key, p.pop() if len(p) == 1 else -1), []).append(cs)
    for key, p in [g for g in groups if g[1] >= 0 and len(groups[g]) < 4]:
        groups.setdefault((key, -1), []).extend(groups.pop((key, p)))
    out = []

    def who(c):
        return c[0][:6], c[1], c[2]        # (one normal a point is enough)

    for (key, p), fs in groups.items():
        verts, idx, fl = [], {}, []
        for cs in fs + [None]:
            if cs is None or len(verts) + len({who(c) for c in cs} - set(idx)) > limb_verts:
                if fl:
                    out.append((key, max(p, 0), p < 0, verts, fl))
                verts, idx, fl = [], {}, []
            if cs is None:
                break
            f = []
            for c in cs:
                v = c[0][:6] + struct.pack("<H", c[1] if p < 0 else 0) + c[0][8:]
                if who(c) not in idx:
                    idx[who(c)] = len(verts)
                    verts.append(v)
                f.append(idx[who(c)])
            fl.append(tuple(f))
    return out
