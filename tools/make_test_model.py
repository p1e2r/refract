#!/usr/bin/env python3
"""Write a procedural test model set (.mdl v49 / .vvd / .dx90.vtx) for Refract's loader tests.
Usage: make_test_model.py OUTDIR   (writes OUTDIR/models/test/box.*, box2.*, hinge.* (+ hinge.ani), plus materials)
Original shapes: a beveled box 32x32x48 with 2 materials; box2 = same with 2 bones; hinge = an original 2-bone
hinge (base slab + lid) with animated sequences, a second body part (bodygroup) and an external .ani block.
See build_hinge() for the exact animation content (tests/test_mdl_anim.cpp checks it analytically)."""
import math, os, struct, sys
import numpy as np

CHECKSUM = 0x1234ABCD

def bevel_box(hx=16.0, hy=16.0, hz=24.0, b=3.0):
    """Beveled box as a 3D grid: octagonal-corner box built from 8 'corner groups' is overkill;
    use a chamfered box: each face is inset by b, with 12 edge strips and 8 corner triangles."""
    # Corner points per octant: 3 verts (one per adjacent face). Faces use inset quads.
    verts = []; norms = []; uvs = []; tris_a = []; tris_b = []
    def add(p, n, uv):
        verts.append(p); norms.append(n); uvs.append(uv); return len(verts) - 1
    half = np.array([hx, hy, hz])
    # faces: axis, sign
    face_vi = {}
    for ax in range(3):
        for sg in (-1, 1):
            u, v = [a for a in range(3) if a != ax]
            n = np.zeros(3); n[ax] = sg
            ids = {}
            for su in (-1, 1):
                for sv in (-1, 1):
                    p = np.zeros(3); p[ax] = sg * half[ax]
                    p[u] = su * (half[u] - b); p[v] = sv * (half[v] - b)
                    ids[(su, sv)] = add(p, n, ((su + 1) / 2, (sv + 1) / 2))
            face_vi[(ax, sg)] = (u, v, ids)
            # winding: clockwise-front (Source): flip relative to CCW
            def quad(a, b_, c, d, flip):
                t = [(a, b_, c), (a, c, d)]
                return [(x, z, y) for (x, y, z) in t] if flip else t
            flip = (sg > 0) != ((u, v) == (0, 1) or (u, v) == (1, 2) or False)
            q = quad(ids[(-1, -1)], ids[(1, -1)], ids[(1, 1)], ids[(-1, 1)], flip)
            # material 0 for +/-Z faces, material 1 for the rest
            (tris_a if ax == 2 else tris_b).extend(q)
    # bevel strips: connect face ax1 sg1 to face ax2 sg2 via edge quad using new verts with blended normals
    for (ax1, ax2) in ((0, 1), (0, 2), (1, 2)):
        for s1 in (-1, 1):
            for s2 in (-1, 1):
                third = 3 - ax1 - ax2
                for st in (-1, 1):
                    pass
                # two ends along the third axis
                pts = []
                for st in (-1, 1):
                    for (ax, s) in ((ax1, s1), (ax2, s2)):
                        p = np.zeros(3)
                        p[ax1] = s1 * (half[ax1] - (b if ax == ax2 else 0))
                        p[ax2] = s2 * (half[ax2] - (b if ax == ax1 else 0))
                        p[third] = st * (half[third] - b)
                        n = np.zeros(3); n[ax1] = s1; n[ax2] = s2; n /= np.linalg.norm(n)
                        pts.append(add(p, n, (0.5, (st + 1) / 2)))
                # pts: [st-1:a, st-1:b, st+1:a, st+1:b]
                a0, b0, a1, b1 = pts
                flip = (s1 * s2 > 0) ^ (ax1 == 0 and ax2 == 2)
                t = [(a0, b0, b1), (a0, b1, a1)]
                if flip: t = [(x, z, y) for (x, y, z) in t]
                tris_b.extend(t)
    return (np.array(verts, dtype=np.float32), np.array(norms, dtype=np.float32),
            np.array(uvs, dtype=np.float32), tris_a, tris_b)

def pad(b, a=4):
    return b + b"\0" * ((-len(b)) % a)

def build(two_bones):
    V, N, UV, ta, tb = bevel_box()
    nv = len(V)
    # --- VVD (with a fixup table that reorders: two runs, to exercise fixups) ---
    verts = bytearray()
    for i in range(nv):
        w = (1.0, 0.0, 0.0); bones = (0, 0, 0); nb = 1
        if two_bones and V[i][2] > 0:
            w = (0.75, 0.25, 0.0); bones = (1, 0, 0); nb = 2
        verts += struct.pack("<3f3Bb", *w, *bones, nb)
        verts += struct.pack("<3f3f2f", *V[i], *N[i], *UV[i])
    tang = b"".join(struct.pack("<4f", 1, 0, 0, 1) for _ in range(nv))
    half = nv // 2
    fix = struct.pack("<3i", 0, 0, half) + struct.pack("<3i", 0, half, nv - half)
    hdr = 64
    fixOff = hdr; vOff = fixOff + len(fix); tOff = vOff + len(verts)
    nlod = [nv] * 8
    vvd = b"IDSV" + struct.pack("<3i", 4, CHECKSUM, 1) + struct.pack("<8i", *nlod) + \
        struct.pack("<4i", 2, fixOff, vOff, tOff) + fix + bytes(verts) + tang
    # --- MDL ---
    nbones = 2 if two_bones else 1
    out = bytearray(408)
    def put(off, fmt, *a): struct.pack_into(fmt, out, off, *a)
    out[0:4] = b"IDST"
    put(4, "<ii", 49, CHECKSUM)
    nm = b"models/test/box2.mdl" if two_bones else b"models/test/box.mdl"
    out[12:12 + len(nm)] = nm
    put(80, "<3f", 0, 0, 24); put(92, "<3f", 0, 0, 0)
    put(104, "<3f", -16, -16, -24); put(116, "<3f", 16, 16, 24)
    put(128, "<3f", -16, -16, -24); put(140, "<3f", 16, 16, 24)
    put(152, "<i", 0)
    # sections appended after header; record offsets
    body = bytearray()
    def base(): return 408 + len(body)
    # bones
    bones_off = base()
    strs = {}
    bone_blob = bytearray()
    names = [b"root", b"top"][:nbones]
    for i in range(nbones):
        b = bytearray(216)
        struct.pack_into("<i", b, 4, -1 if i == 0 else 0)
        struct.pack_into("<3f", b, 32, 0, 0, 0 if i == 0 else 8)
        struct.pack_into("<4f", b, 44, 0, 0, 0, 1)
        ptb = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -(0 if i == 0 else 8)]
        struct.pack_into("<12f", b, 96, *ptb)
        bone_blob += b
    body += bone_blob
    # bone names: patch sznameindex (relative to bone)
    name_off_base = base()
    nstr = bytearray()
    for i in range(nbones):
        rel = (name_off_base + len(nstr)) - (bones_off + i * 216)
        struct.pack_into("<i", body, i * 216, rel)
        nstr += names[i] + b"\0"
    body += nstr; body += b"\0" * ((-len(body)) % 4)
    # sequences (1, 212 bytes)
    seq_off = base()
    seq = bytearray(212)
    body += seq
    lbl_off = base()
    struct.pack_into("<i", body, seq_off - 408 + 4, lbl_off - seq_off)
    body += b"idle\0"; body += b"\0" * ((-len(body)) % 4)
    # textures
    tex_off = base()
    texnames = [b"box_top", b"box_side"]
    tex_blob = bytearray(64 * 2)
    body += tex_blob
    tn_off = base()
    tstr = bytearray()
    for i, t in enumerate(texnames):
        rel = (tn_off + len(tstr)) - (tex_off + i * 64)
        struct.pack_into("<i", body, tex_off - 408 + i * 64, rel)
        tstr += t + b"\0"
    body += tstr; body += b"\0" * ((-len(body)) % 4)
    # cdtextures (2 dirs: first lacks the vmts so resolution must fall to second)
    cdstrs = [b"models/nothere/", b"models/test/"]
    cd_off = base()
    body += b"\0" * (4 * len(cdstrs))
    cs_off = base()
    cstr = bytearray()
    for i, s in enumerate(cdstrs):
        struct.pack_into("<i", body, cd_off - 408 + i * 4, cs_off + len(cstr))
        cstr += s + b"\0"
    body += cstr; body += b"\0" * ((-len(body)) % 4)
    # skins: 2 families x 2 refs
    skin_off = base()
    body += struct.pack("<4h", 0, 1, 1, 0)
    body += b"\0" * ((-len(body)) % 4)
    # bodyparts: 1 bodypart, 1 model, 2 meshes
    bp_off = base()
    body += b"\0" * 16
    model_off = base()
    body += b"\0" * 148
    mesh_off = base()
    body += b"\0" * (116 * 2)
    bpn = base()
    body += b"box\0"; body += b"\0" * ((-len(body)) % 4)
    struct.pack_into("<4i", body, bp_off - 408, bpn - bp_off, 1, 0, model_off - bp_off)
    mo = model_off - 408
    struct.pack_into("<i", body, mo + 72, 2)                  # nummeshes
    struct.pack_into("<i", body, mo + 76, mesh_off - model_off)
    struct.pack_into("<i", body, mo + 80, nv)
    struct.pack_into("<i", body, mo + 84, 0)                  # vertexindex bytes
    # mesh vertex offsets: vertices not partitioned by mesh; vertexoffset 0 for both
    for k in range(2):
        mp = mesh_off - 408 + k * 116
        struct.pack_into("<i", body, mp, k)                   # material (skinref)
        struct.pack_into("<i", body, mp + 4, -(mesh_off + k * 116 - model_off))
        struct.pack_into("<i", body, mp + 8, nv)
        struct.pack_into("<i", body, mp + 12, 0)
    struct.pack_into("<i", out, 156, nbones); struct.pack_into("<i", out, 160, bones_off)
    put(188, "<ii", 1, seq_off)
    put(204, "<ii", 2, tex_off)
    put(212, "<ii", 2, cd_off)
    put(220, "<iii", 2, 2, skin_off)
    put(232, "<ii", 1, bp_off)
    mdl = bytes(out) + bytes(body)
    struct.pack_into("<i", (b := bytearray(mdl)), 76, len(mdl)); mdl = bytes(b)

    # --- VTX (v7), v49 layouts: strip group 33 bytes, strip 35 bytes ---
    def strip_group(tris, as_strip):
        # vertices: unique list of vvd indices used
        used = sorted({v for t in tris for v in t})
        loc = {v: i for i, v in enumerate(used)}
        vbytes = b"".join(struct.pack("<3BBH3b", 0, 0, 0, 1, v, 0, 0, 0) for v in used)
        if as_strip:
            idx = []
            for t in tris:   # emit each triangle as its own 3-index strip-ish chunk handled by separate strips
                idx.append([loc[x] for x in t])
        else:
            idx = [[loc[x] for t in tris for x in t]]
        flat = [i for s in idx for i in s]
        ibytes = struct.pack("<%dH" % len(flat), *flat)
        strips = bytearray(); ioff = 0
        for s in idx:
            fl = 0x2 if as_strip else 0x1
            strips += struct.pack("<iiiihBii", len(s), ioff, 0, 0, 1, fl, 0, 0) + b"\0" * 8
            ioff += len(s)
        assert len(strips) == 35 * len(idx), len(strips)
        sg_hdr = 33
        vo = sg_hdr; io = vo + len(vbytes); so = io + len(ibytes)
        hdr = struct.pack("<6iB", len(used), vo, len(flat), io, len(idx), so, 0) + struct.pack("<2i", 0, 0)
        assert len(hdr) == 33
        return hdr + vbytes + ibytes + bytes(strips)
    # mesh 0 as tri list, mesh 1 as one tri-strip-ified (each tri own strip, flagged strip)
    sgs = [strip_group(ta, False), strip_group(tb, True)]
    # layout: header(36) | bodypart(8) | model(8) | lod(12) | meshes(2*9) | stripgroups
    hdr_sz = 36; bpo = hdr_sz; mdo = bpo + 8; lodo = mdo + 8; meo = lodo + 12; sgo = meo + 18
    blob = bytearray()
    meshes = bytearray()
    cur = sgo
    for k, sgb in enumerate(sgs):
        mstart = meo + k * 9
        meshes += struct.pack("<iiB", 1, cur - mstart, 0)
        blob += sgb; cur += len(sgb)
    vtx = struct.pack("<iiHHiiiiii", 7, 24, 3, 3, 3, CHECKSUM, 1, 0, 1, bpo)
    vtx += struct.pack("<ii", 1, 8)                 # bodypart: 1 model @ +8
    vtx += struct.pack("<ii", 1, 8)                 # model: 1 lod @ +8
    vtx += struct.pack("<ii", 2, 12) + struct.pack("<f", 0.0)  # lod: 2 meshes @ +12
    vtx += bytes(meshes) + bytes(blob)
    return mdl, vvd, vtx


# ---------------------------------------------------------------------------------------------- hinge model
HINGE_ROTSCALE = math.pi / 32768.0     # radians per animvalue unit (all three rotation channels)
HINGE_POSSCALE = 1.0 / 256.0           # units per animvalue unit
HINGE_FRAMES = 31                      # frames 0..30: the lid rotates 90 degrees over 30 frames
HINGE_SECTION = 10                     # "close" is split in sections of 10 frames (and lives in hinge.ani)

def hinge_open_angle(f):   # lid pitch (about +Y, radians) in "open" at frame f: 0 -> -90 deg (lid lifts)
    return -0.5 * math.pi * f / 30.0

def hinge_open_lift(f):    # lid extra z offset in "open" at frame f
    return 4.0 * f / 30.0

def hinge_close_angle(f):  # "close": -90 -> 0 over frames 0..24, then holds 0 (exercises RLE repeats)
    return -0.5 * math.pi * (1.0 - min(f, 24) / 24.0)

HINGE_AIM = math.radians(45.0)   # "aim" blends lid yaw -45 (pose param -45) .. +45 (pose param +45)

def box_mesh(mn, mx, bones):
    """Axis-aligned box: 24 verts (flat normals), 12 tris, Source clockwise-front winding.
    bones(p) -> ((b0,b1,b2), (w0,w1,w2), n)"""
    V = []; T = []
    for ax in range(3):
        for sg in (-1, 1):
            u, v = [a for a in range(3) if a != ax]
            if sg < 0: u, v = v, u          # keep (u x v) == outward normal
            n = [0.0, 0.0, 0.0]; n[ax] = float(sg)
            base = len(V)
            for (su, sv) in ((0, 0), (1, 0), (1, 1), (0, 1)):
                p = [0.0, 0.0, 0.0]
                p[ax] = mx[ax] if sg > 0 else mn[ax]
                p[u] = mx[u] if su else mn[u]
                p[v] = mx[v] if sv else mn[v]
                V.append((p, n, (float(su), float(1 - sv))))
            # CCW (u,v) order is 0,1,2,3 -> clockwise front = reverse
            T += [(base, base + 2, base + 1), (base, base + 3, base + 2)]
    return [(p, n, uv) + bones(p) for (p, n, uv) in V], T

def q48(q):
    x, y, z, w = q
    if w < 0: x, y, z, w = -x, -y, -z, -w   # store with w >= 0 (wneg = 0)
    a = max(0, min(65535, int(round(x * 32768.0 + 32768))))
    b = max(0, min(65535, int(round(y * 32768.0 + 32768))))
    c = max(0, min(32767, int(round(z * 16384.0 + 16384))))
    return struct.pack("<3H", a, b, c)

def q64(q):
    x, y, z, w = q
    wneg = 1 if w < 0 else 0
    enc = lambda f: max(0, min(0x1fffff, int(round(f * 1048576.5 + 1048576.0))))
    v = enc(x) | (enc(y) << 21) | (enc(z) << 42) | (wneg << 63)
    return struct.pack("<Q", v)

def v48(p):
    return np.array(p, dtype=np.float16).tobytes()

def yaw_quat(a):   # rotation about +Z
    return (0.0, 0.0, math.sin(a / 2), math.cos(a / 2))

def rle(values, runs=None):
    """Encode shorts as mstudioanimvalue_t runs. runs: list of (valid, total); default one run."""
    if runs is None: runs = [(len(values), len(values))]
    out = bytearray(); i = 0
    for valid, total in runs:
        out += struct.pack("<BB", valid, total)
        out += struct.pack("<%dh" % valid, *values[i:i + valid])
        i += total
    assert i == len(values), (i, len(values))
    return bytes(out)

def anim_records(recs):
    """recs: list of (bone, flags, payload-bytes). Returns the mstudioanim_t chain with nextoffset links."""
    out = bytearray()
    for k, (bone, flags, payload) in enumerate(recs):
        size = 4 + len(payload); size += (-size) % 2
        nxt = size if k + 1 < len(recs) else 0
        out += struct.pack("<BBh", bone, flags, nxt) + payload + b"\0" * ((-(4 + len(payload))) % 2)
    return bytes(out)

def valueptr_with(channels):
    """channels: 3 x (bytes or None) RLE streams. Returns valueptr(6 bytes) + streams with offsets from the valueptr."""
    offs = []; blob = bytearray(); cur = 6
    for ch in channels:
        if ch is None: offs.append(0); continue
        offs.append(cur); blob += ch; cur += len(ch)
    return struct.pack("<3h", *offs) + bytes(blob)

def rot_short(a): return int(round(a / HINGE_ROTSCALE))
def pos_short(p): return int(round(p / HINGE_POSSCALE))

class Blob:
    def __init__(self, size=0): self.b = bytearray(size)
    def alloc(self, n, align=4):
        self.b += b"\0" * ((-len(self.b)) % align); o = len(self.b); self.b += b"\0" * n; return o
    def put(self, off, fmt, *a): struct.pack_into(fmt, self.b, off, *a)
    def add(self, data, align=4):
        o = self.alloc(len(data), align); self.b[o:o + len(data)] = data; return o
    def str(self, s): return self.add(s.encode() + b"\0", 1)

def build_hinge():
    CHK = 0x5EED1234
    # ---- geometry: base slab (bone 0), lid (bone 1, hinge-edge verts 50/50), knob on the lid (bone 1)
    base_v, base_t = box_mesh((-16, -16, 0), (16, 16, 8), lambda p: ((0, 0, 0), (1.0, 0.0, 0.0), 1))
    def lid_w(p):
        return ((1, 0, 0), (0.5, 0.5, 0.0), 2) if abs(p[0]) < 1e-6 else ((1, 0, 0), (1.0, 0.0, 0.0), 1)
    lid_v, lid_t = box_mesh((0, -12, 8), (32, 12, 12), lid_w)
    knob_v, knob_t = box_mesh((24, -3, 12), (30, 3, 18), lambda p: ((1, 0, 0), (1.0, 0.0, 0.0), 1))
    allv = base_v + lid_v + knob_v
    nb, nl, nk = len(base_v), len(lid_v), len(knob_v)
    # ---- VVD (no fixups)
    vb = bytearray()
    for (p, n, uv, bones, w, cnt) in allv:
        vb += struct.pack("<3f3Bb", *w, *bones, cnt) + struct.pack("<3f3f2f", *p, *n, *uv)
    tang = b"".join(struct.pack("<4f", 1, 0, 0, 1) for _ in allv)
    vvd = b"IDSV" + struct.pack("<3i", 4, CHK, 1) + struct.pack("<8i", *([len(allv)] * 8)) + \
        struct.pack("<4i", 0, 0, 64, 64 + len(vb)) + bytes(vb) + tang
    # ---- .ani: header ("IDAG", version, checksum, name[64], datasize) then block 1 = "close" sections
    ani = Blob(); ani.add(b"IDAG" + struct.pack("<ii", 49, CHK) + b"models/test/hinge.ani".ljust(64, b"\0") + b"\0" * 4)
    blk_start = ani.alloc(0, 16)
    sec_index = []
    nsec = (HINGE_FRAMES - 1) // HINGE_SECTION + 2       # 4 data sections (+ the trailing last-frame one)
    for sec in range(nsec):
        if sec == nsec - 1:
            frames = [HINGE_FRAMES - 1]                   # last frame lives alone in the final section
        else:
            f0 = sec * HINGE_SECTION
            frames = list(range(f0, min(f0 + HINGE_SECTION, HINGE_FRAMES - 1) + 1))
        if not frames: frames = [HINGE_FRAMES - 1]
        vals = [rot_short(hinge_close_angle(f)) for f in frames]
        # RLE: store values until they stop changing, the rest repeats (valid < total)
        valid = len(vals)
        while valid > 1 and vals[valid - 1] == vals[valid - 2]: valid -= 1
        lid = valueptr_with([None, rle(vals, [(valid, len(vals))]), None])
        recs = anim_records([(0, 0x20, q64((0.0, 0.0, 0.0, 1.0))),          # root RAWROT2 (identity)
                             (1, 0x08, lid)])                                 # lid ANIMROT
        off = ani.add(recs, 4)
        sec_index.append(off - blk_start)
    blk_end = len(ani.b)
    struct.pack_into("<i", ani.b, 76, blk_end)
    # ---- MDL
    m = Blob(408)
    m.b[0:4] = b"IDST"; m.put(4, "<ii", 49, CHK)
    nm = b"models/test/hinge.mdl"; m.b[12:12 + len(nm)] = nm
    m.put(104, "<3f", -16, -16, 0); m.put(116, "<3f", 32, 16, 18)
    m.put(128, "<3f", -16, -16, 0); m.put(140, "<3f", 32, 16, 18)
    # bones
    bones_off = m.alloc(216 * 2)
    for i, (name, parent, pos) in enumerate((("base", -1, (0, 0, 0)), ("lid", 0, (0, 0, 8)))):
        b = bones_off + i * 216
        m.put(b + 4, "<i", parent)
        m.put(b + 32, "<3f", *pos); m.put(b + 44, "<4f", 0, 0, 0, 1); m.put(b + 60, "<3f", 0, 0, 0)
        m.put(b + 72, "<3f", *([HINGE_POSSCALE] * 3)); m.put(b + 84, "<3f", *([HINGE_ROTSCALE] * 3))
        m.put(b + 96, "<12f", 1, 0, 0, -pos[0], 0, 1, 0, -pos[1], 0, 0, 1, -pos[2])
        m.put(b, "<i", m.str(name) - b)
    # pose parameter
    pp_off = m.alloc(20)
    m.put(pp_off + 4, "<i3f", 0, -45.0, 45.0, 0.0); m.put(pp_off, "<i", m.str("aim_yaw") - pp_off)
    # animation descs
    anims = ["@idle", "@open", "@close", "@aim_left", "@aim_right"]
    ad_off = m.alloc(100 * len(anims))
    def ad(i): return ad_off + i * 100
    for i, n in enumerate(anims):
        m.put(ad(i), "<i", -ad(i)); m.put(ad(i) + 4, "<i", m.str(n) - ad(i)); m.put(ad(i) + 8, "<f", 30.0)
    # 0 idle: all zeros
    m.put(ad(0) + 12, "<ii", 0x20, 1)
    # 1 open: inline; root RAWROT+RAWPOS (identity / zero), lid ANIMROT (y, 2 runs) + ANIMPOS (z)
    yv = [rot_short(hinge_open_angle(f)) for f in range(HINGE_FRAMES)]
    zv = [pos_short(hinge_open_lift(f)) for f in range(HINGE_FRAMES)]
    lid_rot = valueptr_with([None, rle(yv, [(10, 10), (21, 21)]), None])
    lid_pos = valueptr_with([None, None, rle(zv)])
    # pos valueptr directly follows the rot valueptr (6 bytes); stream offsets are relative to each valueptr
    rv = struct.unpack("<3h", lid_rot[:6]); pv = struct.unpack("<3h", lid_pos[:6])
    rstreams = lid_rot[6:]; pstreams = lid_pos[6:]
    rv2 = [o + 6 if o else 0 for o in rv]                  # rot streams after both valueptrs
    pv2 = [o - 6 + len(rstreams) + 6 if o else 0 for o in pv]
    lid_payload = struct.pack("<3h", *rv2) + struct.pack("<3h", *pv2) + rstreams + pstreams
    recs = anim_records([(0, 0x03, q48((0.0, 0.0, 0.0, 1.0)) + v48((0.0, 0.0, 0.0))), (1, 0x0C, lid_payload)])
    m.put(ad(1) + 12, "<ii", 0, HINGE_FRAMES)
    m.put(ad(1) + 52, "<ii", 0, m.add(recs) - ad(1))
    # 2 close: in hinge.ani block 1, sectioned
    m.put(ad(2) + 12, "<ii", 0, HINGE_FRAMES)
    sec_tab = m.alloc(8 * len(sec_index))
    for k, o in enumerate(sec_index): m.put(sec_tab + 8 * k, "<ii", 1, o)
    m.put(ad(2) + 52, "<ii", 1, sec_index[0])
    m.put(ad(2) + 80, "<ii", sec_tab - ad(2), HINGE_SECTION)
    # 3/4 aim_left (lid RAWROT2 yaw -45) / aim_right (lid RAWROT yaw +45), 1 frame each
    for i, (fl, data) in ((3, (0x20, q64(yaw_quat(-HINGE_AIM)))), (4, (0x02, q48(yaw_quat(HINGE_AIM))))):
        m.put(ad(i) + 12, "<ii", 0, 1)
        m.put(ad(i) + 52, "<ii", 0, m.add(anim_records([(1, fl, data)])) - ad(i))
    # sequences
    seqs = [("idle", "ACT_IDLE", 0x1, [0], (1, 1)), ("open", "", 0, [1], (1, 1)),
            ("close", "", 0, [2], (1, 1)), ("aim", "", 0x1, [3, 4], (2, 1))]
    sq_off = m.alloc(212 * len(seqs))
    for i, (lbl, act, flags, al, gs) in enumerate(seqs):
        s = sq_off + i * 212
        m.put(s, "<i", -s); m.put(s + 4, "<i", m.str(lbl) - s)
        m.put(s + 8, "<i", (m.str(act) - s) if act else 0)
        m.put(s + 12, "<i", flags)
        m.put(s + 56, "<i", len(al)); m.put(s + 60, "<i", m.add(struct.pack("<%dh" % len(al), *al), 2) - s)
        m.put(s + 68, "<ii", *gs)
        m.put(s + 76, "<ii", 0 if lbl == "aim" else -1, -1)
        m.put(s + 84, "<ff", -45.0 if lbl == "aim" else 0.0, 0.0); m.put(s + 92, "<ff", 45.0 if lbl == "aim" else 0.0, 0.0)
        m.put(s + 104, "<ff", 0.2, 0.2)
        m.put(s + 156, "<i", m.add(struct.pack("<2f", 1.0, 1.0)) - s)
        if lbl == "open":   # one event at the middle of the sequence
            ev = m.alloc(80)
            m.put(ev, "<fii", 0.5, 5004, 0); opt = b"hello"; m.b[ev + 12:ev + 12 + len(opt)] = opt
            m.put(ev + 76, "<i", m.str("AE_TEST") - ev)
            m.put(s + 24, "<ii", 1, ev - s)
    # textures / cd / skins
    tex_off = m.alloc(64 * 2)
    for i, t in enumerate(("hinge_base", "hinge_lid")):
        m.put(tex_off + 64 * i, "<i", m.str(t) - (tex_off + 64 * i))
    cd_off = m.alloc(4); m.put(cd_off, "<i", m.str("models/test/"))
    skin_off = m.add(struct.pack("<4h", 0, 1, 1, 0))
    # body parts: "hinge" (1 model, 2 meshes), "knob" (base 1: "blank" / "knob")
    bp_off = m.alloc(16 * 2)
    md_h = m.alloc(148); md_b = m.alloc(148); md_k = m.alloc(148)
    me_h = m.alloc(116 * 2); me_k = m.alloc(116)
    m.put(bp_off, "<4i", m.str("hinge") - bp_off, 1, 1, md_h - bp_off)
    m.put(bp_off + 16, "<4i", m.str("knob") - (bp_off + 16), 2, 1, md_b - (bp_off + 16))
    for md, name, nmesh, meo, nverts, vfirst in ((md_h, b"hinge", 2, me_h, nb + nl, 0), (md_b, b"blank", 0, 0, 0, 0),
                                                 (md_k, b"knob", 1, me_k, nk, nb + nl)):
        m.b[md:md + len(name)] = name
        m.put(md + 72, "<ii", nmesh, (meo - md) if nmesh else 0)
        m.put(md + 80, "<ii", nverts, vfirst * 48)
    for k, (mat, nv, vo) in enumerate(((0, nb, 0), (1, nl, nb))):
        mp = me_h + 116 * k
        m.put(mp, "<iiii", mat, md_h - mp, nv, vo)
    m.put(me_k, "<iiii", 0, md_k - me_k, nk, 0)
    # header tables
    m.put(156, "<ii", 2, bones_off)
    m.put(180, "<ii", len(anims), ad_off)
    m.put(188, "<ii", len(seqs), sq_off)
    m.put(204, "<ii", 2, tex_off); m.put(212, "<ii", 1, cd_off)
    m.put(220, "<iii", 2, 2, skin_off)
    m.put(232, "<ii", 2, bp_off)
    m.put(300, "<ii", 1, pp_off)
    m.put(348, "<i", m.str("models\\test\\hinge.ani"))
    blocks = m.add(struct.pack("<4i", 0, 0, blk_start, blk_end))
    m.put(352, "<ii", 2, blocks)
    m.put(76, "<i", len(m.b))
    mdl = bytes(m.b)
    # ---- VTX v7 (strip group 33 bytes, strip 35 bytes), trilists
    def sg_bytes(tris, vfirst):
        used = sorted({v for t in tris for v in t}); loc = {v: i for i, v in enumerate(used)}
        vbytes = b"".join(struct.pack("<3BBH3b", 0, 0, 0, 1, v - vfirst, 0, 0, 0) for v in used)
        flat = [loc[x] for t in tris for x in t]
        ib = struct.pack("<%dH" % len(flat), *flat)
        strip = struct.pack("<iiiihBii", len(flat), 0, len(used), 0, 1, 0x1, 0, 0) + b"\0" * 8
        hdr = struct.pack("<6iB", len(used), 33, len(flat), 33 + len(vbytes), 1, 33 + len(vbytes) + len(ib), 0) + b"\0" * 8
        return hdr + vbytes + ib + strip
    # meshes per model: list of (tris, vfirst) with tris as absolute vvd vertex ids, vfirst = mesh's first vertex
    off = lambda T, o: [(a + o, b + o, c + o) for (a, b, c) in T]
    models = [[[(off(base_t, 0), 0), (off(lid_t, nb), nb)]], [[], [(off(knob_t, nb + nl), nb + nl)]]]
    v = Blob(36)
    v.put(0, "<iiHHiiiiii", 7, 24, 3, 3, 3, CHK, 1, 0, len(models), 36)
    bps = v.alloc(8 * len(models))
    for bi, mods in enumerate(models):
        mt = v.alloc(8 * len(mods))
        v.put(bps + 8 * bi, "<ii", len(mods), mt - (bps + 8 * bi))
        for mi, meshes in enumerate(mods):
            lod = v.alloc(12)
            v.put(mt + 8 * mi, "<ii", 1, lod - (mt + 8 * mi))
            mtab = v.alloc(9 * len(meshes), 1)
            v.put(lod, "<iif", len(meshes), mtab - lod, 0.0)
            for k, (tris, vfirst) in enumerate(meshes):
                sg = v.add(sg_bytes(tris, vfirst), 1)
                v.put(mtab + 9 * k, "<iiB", 1, sg - (mtab + 9 * k), 0)
    return mdl, vvd, bytes(v.b), bytes(ani.b)

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "/tmp/refract_test_model"
    d = os.path.join(out, "models", "test"); os.makedirs(d, exist_ok=True)
    md = os.path.join(out, "materials", "models", "test"); os.makedirs(md, exist_ok=True)
    for name, two in (("box", False), ("box2", True)):
        mdl, vvd, vtx = build(two)
        for ext, data in ((".mdl", mdl), (".vvd", vvd), (".dx90.vtx", vtx)):
            with open(os.path.join(d, name + ext), "wb") as f: f.write(data)
    mdl, vvd, vtx, ani = build_hinge()
    for ext, data in ((".mdl", mdl), (".vvd", vvd), (".dx90.vtx", vtx), (".ani", ani)):
        with open(os.path.join(d, "hinge" + ext), "wb") as f: f.write(data)
    for v, tex in (("hinge_base", "rftest/black_metal"), ("hinge_lid", "rftest/white_panel")):
        with open(os.path.join(md, v + ".vmt"), "w") as f:
            f.write('"VertexLitGeneric"\n{\n\t"$basetexture" "%s"\n}\n' % tex)
    for v in ("box_top", "box_side"):
        with open(os.path.join(md, v + ".vmt"), "w") as f:
            f.write('"VertexLitGeneric"\n{\n\t"$basetexture" "models/test/%s"\n}\n' % v)
    print(out)

if __name__ == "__main__":
    main()
