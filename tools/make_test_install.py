#!/usr/bin/env python3
"""Refract synthetic test install generator (MIT).

Builds a fake "Portal 2" install made ONLY of original procedural content
(no Valve data): VPK v2 dir + archive, VMT/VTF materials, a BSP v21 map.

Usage: python3 tools/make_test_install.py OUTDIR
"""
import io
import math
import os
import struct
import sys
import zipfile
import zlib

import numpy as np

# ----------------------------------------------------------------- textures
FMT = {"RGBA8888": 0, "BGRA8888": 12, "DXT1": 13, "DXT5": 15}


def mip_chain(a):
    out = [a]
    while out[-1].shape[0] > 1 or out[-1].shape[1] > 1:
        b = out[-1]
        h, w = b.shape[:2]
        if h > 1:
            b = (b[0::2] + b[1::2]) / 2
        if w > 1:
            b = (b[:, 0::2] + b[:, 1::2]) / 2
        out.append(b)
    return out


def blocks_of(img):
    h, w, c = img.shape
    bh, bw = (h + 3) // 4, (w + 3) // 4
    p = np.pad(img, ((0, bh * 4 - h), (0, bw * 4 - w), (0, 0)), mode="edge")
    return p.reshape(bh, 4, bw, 4, c).transpose(0, 2, 1, 3, 4).reshape(bh * bw, 16, c)


def to565(c):
    r = np.clip(np.rint(c[:, 0] * 31 / 255), 0, 31).astype(np.uint32)
    g = np.clip(np.rint(c[:, 1] * 63 / 255), 0, 63).astype(np.uint32)
    b = np.clip(np.rint(c[:, 2] * 31 / 255), 0, 31).astype(np.uint32)
    return ((r << 11) | (g << 5) | b).astype(np.uint16)


def from565(v):
    v = v.astype(np.uint32)
    return np.stack([((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63,
                     (v & 31) * 255 / 31], -1)


def encode_dxt1(img):
    """Simple DXT1: per 4x4 block color0=max, color1=min (RGB565, c0>c1)."""
    b = blocks_of(np.asarray(img, np.float32)[..., :3])
    c0, c1 = to565(b.max(1)), to565(b.min(1))  # packed 565 is monotone => c0>=c1
    p0, p1 = from565(c0), from565(c1)
    pal = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3], 1)
    d = ((b[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)
    idx = d.argmin(-1).astype(np.uint32)
    idx[c0 == c1] = 0
    bits = np.bitwise_or.reduce(idx << (np.arange(16, dtype=np.uint32) * 2), axis=1)
    out = np.zeros(len(b), dtype=[("c0", "<u2"), ("c1", "<u2"), ("i", "<u4")])
    out["c0"], out["c1"], out["i"] = c0, c1, bits
    return out.tobytes()


def encode_dxt5(img):
    img = np.asarray(img, np.float32)
    col = encode_dxt1(img)
    al = blocks_of(img[..., 3:4])[:, :, 0]
    out = bytearray()
    for n, blk in enumerate(al):
        hi, lo = int(round(blk.max())), int(round(blk.min()))
        if hi == lo:
            bits = 0
        else:
            pal = [hi, lo] + [((8 - i) * hi + (i - 1) * lo) / 7 for i in range(2, 8)]
            bits = 0
            for k, v in enumerate(blk):
                bits |= int(np.abs(np.array(pal) - v).argmin()) << (3 * k)
        out += bytes([hi, lo]) + bits.to_bytes(6, "little") + col[n * 8:n * 8 + 8]
    return bytes(out)


def encode_level(fmt, m):
    m8 = np.clip(np.rint(m), 0, 255).astype(np.uint8)
    if fmt == "DXT1":
        return encode_dxt1(m)
    if fmt == "DXT5":
        return encode_dxt5(m)
    if fmt == "BGRA8888":
        return m8[..., [2, 1, 0, 3]].tobytes()
    return m8.tobytes()  # RGBA8888


def make_vtf(rgba, fmt, minor, resources=False, flags=0):
    h, w = rgba.shape[:2]
    mips = mip_chain(rgba.astype(np.float32))
    low = encode_dxt1(next(m for m in mips if m.shape[0] == 16 and m.shape[1] == 16))
    high = b"".join(encode_level(fmt, m) for m in reversed(mips))  # smallest first
    hdr_size = 80 + (16 if resources else 0)
    refl = (np.mean(rgba[..., :3] / 255.0, axis=(0, 1)) ** 2.2).astype(float)
    hdr = b"VTF\0" + struct.pack("<IIIHHIHH", 7, minor, hdr_size, w, h, flags, 1, 0)
    hdr += b"\0" * 4 + struct.pack("<3f", *refl) + b"\0" * 4 + struct.pack("<f", 1.0)
    hdr += struct.pack("<iBiBBH", FMT[fmt], len(mips), FMT["DXT1"], 16, 16, 1)
    assert len(hdr) == 65
    if minor >= 3:
        hdr += b"\0" * 3 + struct.pack("<I", 2 if resources else 0) + b"\0" * 8
    else:
        hdr += b"\0" * 15
    if resources:
        hdr += b"\x01\0\0\0" + struct.pack("<I", hdr_size)
        hdr += b"\x30\0\0\0" + struct.pack("<I", hdr_size + len(low))
    assert len(hdr) == hdr_size
    return hdr + low + high


def tex_white_panel(n=256):
    y, x = np.mgrid[0:n, 0:n]
    rng = np.random.default_rng(1)
    v = 205 + rng.integers(-4, 5, (n, n)).astype(np.float32)
    seam = ((x % 128) < 3) | ((y % 128) < 3)
    v = np.where(seam, 110, v)
    return np.stack([v, v, v * 1.02, np.full_like(v, 255)], -1).clip(0, 255)


def tex_black_metal(n=128):
    rng = np.random.default_rng(2)
    noise = rng.normal(0, 1, (n, n))
    k = np.ones(17) / 17  # horizontal blur => brushed look
    v = np.stack([np.convolve(np.pad(r, 8, mode="wrap"), k, "valid") for r in noise])
    v = 52 + v * 55
    return np.stack([v, v, v * 1.05, np.full_like(v, 255)], -1).clip(0, 255)


def tex_floor(n=128):
    y, x = np.mgrid[0:n, 0:n]
    v = 150 + 20 * ((x // 32 + y // 32) % 2).astype(np.float32)
    v = np.where(((x % 32) < 2) | ((y % 32) < 2), 80, v)
    return np.stack([v * 0.9, v, v * 1.1, np.full_like(v, 255)], -1).clip(0, 255)


def tex_glass(n=64):
    y, x = np.mgrid[0:n, 0:n]
    d = (x + y) / (2.0 * n)
    r, g, b = 120 + 40 * d, 170 + 40 * d, 230 + 0 * d
    return np.stack([r, g, b, np.full_like(r, 100)], -1).clip(0, 255)


# ---------------------------------------------------------------------- VPK
def build_vpk(entries):
    """entries: [(path, bytes, archive)] archive None => embedded (0x7FFF).
    Returns (dir_bytes, {archive_index: bytes})."""
    tree_d = {}
    for path, data, arch in entries:
        d, _, fn = path.rpartition("/")
        name, _, ext = fn.rpartition(".")
        tree_d.setdefault(ext or " ", {}).setdefault(d or " ", []).append((name, data, arch))
    tree, emb, archives = bytearray(), bytearray(), {}
    for ext in sorted(tree_d):
        tree += ext.encode() + b"\0"
        for d in sorted(tree_d[ext]):
            tree += d.encode() + b"\0"
            for name, data, arch in sorted(tree_d[ext][d]):
                if arch is None:
                    buf, ai = emb, 0x7FFF
                else:
                    buf, ai = archives.setdefault(arch, bytearray()), arch
                off = len(buf)
                buf += data
                tree += name.encode() + b"\0"
                tree += struct.pack("<IHHIIH", zlib.crc32(data) & 0xFFFFFFFF, 0, ai,
                                    off, len(data), 0xFFFF)
            tree += b"\0"
        tree += b"\0"
    tree += b"\0"
    hdr = struct.pack("<7I", 0x55AA1234, 2, len(tree), len(emb), 0, 0, 0)
    return hdr + bytes(tree) + bytes(emb), {k: bytes(v) for k, v in archives.items()}


def read_vpk(dir_bytes, archives):
    """Tiny VPK v2 reader used by the self check. Returns {path: bytes}."""
    sig, ver, tsz, dsz = struct.unpack_from("<4I", dir_bytes, 0)
    assert sig == 0x55AA1234 and ver == 2
    p, base, out = 28, 28 + tsz, {}

    def cstr():
        nonlocal p
        e = dir_bytes.index(b"\0", p)
        s = dir_bytes[p:e].decode()
        p = e + 1
        return s
    while True:
        ext = cstr()
        if not ext:
            break
        while True:
            d = cstr()
            if not d:
                break
            while True:
                n = cstr()
                if not n:
                    break
                crc, pre, ai, off, ln, term = struct.unpack_from("<IHHIIH", dir_bytes, p)
                p += 18
                assert term == 0xFFFF
                src = dir_bytes[base + off:base + off + ln] if ai == 0x7FFF \
                    else archives[ai][off:off + ln]
                assert zlib.crc32(src) & 0xFFFFFFFF == crc
                path = (d + "/" if d != " " else "") + n + ("." + ext if ext != " " else "")
                out[path] = src
    return out


# ---------------------------------------------------------------------- BSP
SOLID = 1
SURF_NODRAW = 0x80
LIGHT_POS = np.array([512.0, 384.0, 320.0])
# axis -> (u axis, v axis) in-plane; CCW-from-front normal sign of (u x v)
UV = {0: (1, 2), 1: (0, 2), 2: (0, 1)}
UVX = {0: 1, 1: -1, 2: 1}

MATS = {  # key: (texdata name (mixed case on purpose), w, h, reflectivity)
    "white": ("RFTEST/WHITE_PANEL", 256, 256, (0.60, 0.60, 0.62)),
    "black": ("RfTest/Black_Metal", 128, 128, (0.04, 0.04, 0.05)),
    "floor": ("rftest/floor", 128, 128, (0.25, 0.28, 0.32)),
    "glass": ("RFTEST/GLASS", 64, 64, (0.20, 0.30, 0.50)),
    "nodraw": ("TOOLS/TOOLSNODRAW", 64, 64, (0.30, 0.30, 0.30)),
    "patched": ("MAPS/RF_TEST_CHAMBER/RFTEST/PATCHED_WALL", 256, 256, (0.60, 0.60, 0.62)),
    "blend": ("RFTEST/BLEND_DISP", 128, 128, (0.15, 0.15, 0.17)),
}


def split_bps(bps, limit=256):
    out = [bps[0]]
    for a, b in zip(bps, bps[1:]):
        n = max(1, math.ceil((b - a) / limit))
        out += [a + (b - a) * i / n for i in range(1, n + 1)]
    return out


def encode_light(rgb):
    vmax = max(max(rgb), 1e-6)
    # linear = (c/255) * 2**exp ; choose exp so max(c) in 128..255
    e = max(-128, min(127, math.ceil(math.log2(vmax))))
    c = [int(min(255, max(0, round(v * 255 / 2.0 ** e)))) for v in rgb]
    return struct.pack("<3Bb", *c, e)


def shade(pos, n):
    d = LIGHT_POS - pos
    dist = max(float(np.linalg.norm(d)), 1.0)
    lam = max(0.0, float(np.dot(n, d / dist)))
    k = 1.3 * lam / (1.0 + (dist / 450.0) ** 2)
    return (0.05 * 0.9 + k * 1.0, 0.05 * 0.95 + k * 0.93, 0.05 * 1.1 + k * 0.82)


class Bsp:
    def __init__(self):
        self.planes, self.plane_ix = [], {}
        self.verts, self.vert_ix = [], {}
        self.edges, self.edge_ix = [(0, 0)], {}
        self.surfedges, self.faces, self.lighting = [], [], bytearray()
        self.texinfos, self.ti_ix = [], {}
        self.texdata, self.td_ix = [], {}
        self.strdata, self.strtab = bytearray(), []
        self.brushes, self.sides = [], []
        self.dispinfo, self.dispverts = [], []

    def plane(self, axis, sign, c):
        d = round(sign * c, 4) + 0.0
        k = (axis, sign, d)
        if k not in self.plane_ix:
            n = [0.0, 0.0, 0.0]
            n[axis] = float(sign)
            self.plane_ix[k] = len(self.planes)
            self.planes.append((n, d, axis))
        return self.plane_ix[k]

    def vert(self, p):
        k = tuple(round(float(x), 4) + 0.0 for x in p)
        if k not in self.vert_ix:
            self.vert_ix[k] = len(self.verts)
            self.verts.append(k)
        return self.vert_ix[k]

    def edge(self, a, b):
        if (a, b) in self.edge_ix:
            return self.edge_ix[(a, b)]
        if (b, a) in self.edge_ix:
            return -self.edge_ix[(b, a)]
        self.edges.append((a, b))
        self.edge_ix[(a, b)] = len(self.edges) - 1
        return len(self.edges) - 1

    def tdata(self, key):
        if key not in self.td_ix:
            name, w, h, refl = MATS[key]
            self.strtab.append(len(self.strdata))
            self.strdata += name.encode() + b"\0"
            self.td_ix[key] = len(self.texdata)
            self.texdata.append((refl, len(self.strtab) - 1, w, h))
        return self.td_ix[key]

    def texinfo(self, axis, key):
        k = (axis, key)
        if k not in self.ti_ix:
            u, v = UV[axis]
            tv0, tv1, lv0, lv1 = [0.0] * 4, [0.0] * 4, [0.0] * 4, [0.0] * 4
            tv0[u], lv0[u] = 4.0, 1 / 16.0   # 0.25 units/texel => 4 texels/unit
            tv1[v] = -4.0 if v == 2 else 4.0  # walls: +Z is up in the image
            lv1[v] = 1 / 16.0                 # 16 world units per luxel
            flags = SURF_NODRAW if key == "nodraw" else 0
            self.ti_ix[k] = len(self.texinfos)
            self.texinfos.append((tv0, tv1, lv0, lv1, flags, self.tdata(key)))
        return self.ti_ix[k]

    def face(self, axis, sign, c, a0, a1, b0, b1, key, disp=False, start=None):
        """Axis-aligned rectangle on plane pos[axis]=c; normal = sign*axis."""
        u, v = UV[axis]

        def P(x, y):
            p = [0.0] * 3
            p[axis], p[u], p[v] = c, x, y
            return tuple(p)
        loop = [P(a0, b0), P(a1, b0), P(a1, b1), P(a0, b1)]  # CCW iff sign==UVX
        if sign == UVX[axis]:
            loop.reverse()  # Source: clockwise seen from the front
        if start is not None:
            loop = loop[loop.index(start):] + loop[:loop.index(start)]
        ids = [self.vert(p) for p in loop]
        first = len(self.surfedges)
        for i in range(4):
            self.surfedges.append(self.edge(ids[i], ids[(i + 1) % 4]))
        nodraw = key == "nodraw"
        n = np.zeros(3)
        n[axis] = sign
        ms, mt = math.floor(a0 / 16), math.floor(b0 / 16)
        ss, st = math.ceil(a1 / 16) - ms, math.ceil(b1 / 16) - mt
        if nodraw:
            styles, lofs, ms, mt, ss, st = (255,) * 4, -1, 0, 0, 0, 0
        else:
            styles, lofs = (0, 255, 255, 255), len(self.lighting)
            for j in range(st + 1):
                for i in range(ss + 1):
                    x = min(max((ms + i) * 16.0, a0), a1)
                    y = min(max((mt + j) * 16.0, b0), b1)
                    self.lighting += encode_light(shade(np.array(P(x, y)), n))
        self.faces.append(dict(
            plane=self.plane(axis, sign, c), first=first, ne=4,
            ti=self.texinfo(axis, key), disp=0 if disp else -1, styles=styles,
            lofs=lofs, area=float((a1 - a0) * (b1 - b0)), mins=(ms, mt), size=(ss, st)))
        return len(self.faces) - 1

    def surface(self, axis, sign, c, ubps, vbps, matfn):
        ub, vb = split_bps(ubps), split_bps(vbps)
        for a0, a1 in zip(ub, ub[1:]):
            for b0, b1 in zip(vb, vb[1:]):
                key = matfn(a0, a1, b0, b1)
                if key is None:
                    continue
                if key == "blend":
                    self.disp_face(axis, sign, c, a0, a1, b0, b1)
                else:
                    self.face(axis, sign, c, a0, a1, b0, b1, key)

    def box_brush(self, mn, mx):
        first = len(self.sides)
        ti = self.texinfo(2, "nodraw")
        for ax in range(3):
            for sign, c in ((1, mx[ax]), (-1, mn[ax])):  # OUTWARD normals
                self.sides.append((self.plane(ax, sign, c), ti, -1, 0, 0))
        self.brushes.append((first, 6, SOLID))

    def disp_face(self, axis, sign, c, a0, a1, b0, b1):
        """Power-3 displacement on a floor quad.

        CONVENTION: the face loop is rotated to start at startPosition
        (= (0,0,0), the SW corner). With the face's clockwise winding seen
        from above, corners are c0=(0,0,0), c1=(0,256,0), c2=(256,256,0),
        c3=(256,0,0). Vertex (x,y), index = y*9+x, sits at
          base = c0 + (x/8)*(c1-c0) + (y/8)*(c3-c0)
        i.e. x runs along world +Y and y runs along world +X. Each dispvert
        has vec=(0,0,1) and dist=height:
          h = 48*sin(pi*x/8)*sin(pi*y/8)*(0.5+0.5*y/8)   (hill, 0 on border,
          taller toward larger y i.e. toward world +X); alpha = x/8*255
          (blend gradient along world +Y).
        """
        start = (0.0, 0.0, 0.0)
        fi = self.face(axis, sign, c, a0, a1, b0, b1, "blend", disp=True, start=start)
        f = self.faces[fi]
        cs = [self.verts[self.edge_vert(f["first"] + i)] for i in range(4)]
        assert cs[0] == start and f["disp"] == 0
        n = 9
        self.dispinfo.append(dict(start=start, vstart=len(self.dispverts), face=fi))
        for y in range(n):
            for x in range(n):
                h = 48 * math.sin(math.pi * x / 8) * math.sin(math.pi * y / 8) \
                    * (0.5 + 0.5 * y / 8)
                self.dispverts.append((0.0, 0.0, 1.0, max(0.0, h), x / 8 * 255.0))

    def edge_vert(self, se_index):
        se = self.surfedges[se_index]
        e = self.edges[abs(se)]
        return e[0] if se > 0 else e[1]


def build_map():
    b = Bsp()
    X, Y, Z = 1024.0, 768.0, 384.0
    # ---- world faces (inward-facing only)
    def floor_mat(x0, x1, y0, y1):
        if x1 <= 256 and y1 <= 256:
            return "blend"
        if x0 >= 704 and x1 <= 960 and y0 >= 480 and y1 <= 704:
            return None  # under platform
        if x0 >= 352 and x1 <= 416 and y0 >= 480 and y1 <= 544:
            return None  # under pillar
        return "floor"
    b.surface(2, 1, 0.0, [0, 256, 352, 416, 704, 960, X], [0, 256, 480, 544, 704, Y], floor_mat)
    b.surface(2, -1, Z, [0, X], [0, Y], lambda *a: "white")                    # ceiling
    b.surface(1, 1, 0.0, [0, X], [0, Z], lambda *a: "white")                   # south
    b.surface(1, -1, Y, [0, 384, 640, X], [0, 128, 320, Z],                    # north+window
              lambda u0, u1, v0, v1: "glass" if (u0 >= 384 and u1 <= 640 and v0 >= 128 and v1 <= 320) else "white")
    b.surface(0, 1, 0.0, [0, 256, 512, Y], [0, 64, 256, Z],                    # west+patched
              lambda u0, u1, v0, v1: "patched" if (u0 >= 256 and u1 <= 512 and v0 >= 64 and v1 <= 256) else "white")
    b.surface(0, -1, X, [0, Y], [0, Z], lambda *a: "black")                    # east
    # platform x704..960 y480..704 z0..128 (top + 4 sides)
    b.face(2, 1, 128.0, 704, 960, 480, 704, "white")
    b.face(0, -1, 704.0, 480, 704, 0, 128, "white")
    b.face(0, 1, 960.0, 480, 704, 0, 128, "white")
    b.face(1, -1, 480.0, 704, 960, 0, 128, "white")
    b.face(1, 1, 704.0, 704, 960, 0, 128, "white")
    n_world = len(b.faces)
    # ---- func_brush pillar x352..416 y480..544 z0..192 (model 1)
    b.face(0, -1, 352.0, 480, 544, 0, 192, "white")
    b.face(0, 1, 416.0, 480, 544, 0, 192, "white")
    b.face(1, -1, 480.0, 352, 416, 0, 192, "white")
    b.face(1, 1, 544.0, 352, 416, 0, 192, "white")
    b.face(2, 1, 192.0, 352, 416, 480, 544, "nodraw")
    n_all = len(b.faces)
    # ---- func_door slab x600..616 y160..288 z0..128 (model 3), opens upward when the floor button is pressed
    b.face(0, -1, 600.0, 160, 288, 0, 128, "black")
    b.face(0, 1, 616.0, 160, 288, 0, 128, "black")
    b.face(1, -1, 160.0, 600, 616, 0, 128, "black")
    b.face(1, 1, 288.0, 600, 616, 0, 128, "black")
    b.face(2, 1, 128.0, 600, 616, 160, 288, "black")
    n_door = len(b.faces)
    # ---- brushes (outward planes): 6 room shell boxes, platform, pillar
    boxes = [((-16, -16, -16), (X + 16, Y + 16, 0)), ((-16, -16, Z), (X + 16, Y + 16, Z + 16)),
             ((-16, -16, 0), (0, Y + 16, Z)), ((X, -16, 0), (X + 16, Y + 16, Z)),
             ((0, -16, 0), (X, 0, Z)), ((0, Y, 0), (X, Y + 16, Z)),
             ((704, 480, 0), (960, 704, 128)), ((352, 480, 0), (416, 544, 192)),
             ((600, 160, 0), (616, 288, 128))]
    for mn, mx in boxes:
        b.box_brush(mn, mx)
    models = [((-16, -16, -16), (X + 16, Y + 16, Z + 16), (0, 0, 0), 0, 0, n_world),
              ((352, 480, 0), (416, 544, 192), (0, 0, 0), 0, n_world, n_all - n_world),
              ((896, 32, 0), (992, 128, 128), (0, 0, 0), 0, n_all, 0),   # model 2: changelevel trigger volume (no faces)
              ((600, 160, 0), (616, 288, 128), (0, 0, 0), 0, n_all, n_door - n_all)]   # model 3: func_door slab
    ents = ('{\n"classname" "worldspawn"\n"skyname" "sky_test"\n}\n'
            '{\n"classname" "info_player_start"\n"origin" "512 384 0"\n"angles" "0 90 0"\n}\n'
            '{\n"classname" "light"\n"origin" "512 384 320"\n"_light" "255 240 220 500"\n}\n'
            '{\n"classname" "prop_weighted_cube"\n"origin" "832 592 144"\n"angles" "0 0 0"\n}\n'
            '{\n"classname" "func_brush"\n"model" "*1"\n"origin" "0 0 0"\n}\n'
            '{\n"classname" "trigger_changelevel"\n"model" "*2"\n"map" "rf_test_loose"\n"landmark" "rf_lm"\n}\n'
            '{\n"classname" "info_landmark"\n"targetname" "rf_lm"\n"origin" "512 384 0"\n}\n'
            '{\n"classname" "func_door"\n"model" "*3"\n"targetname" "rf_door"\n"origin" "0 0 0"\n"movedir" "-90 0 0"\n"speed" "200"\n"lip" "8"\n}\n'
            '{\n"classname" "prop_floor_button"\n"targetname" "rf_button"\n"origin" "300 600 0"\n"angles" "0 0 0"\n'
            '"OnPressed" "rf_door\x1bOpen\x1b\x1b0\x1b-1"\n"OnUnPressed" "rf_door\x1bClose\x1b\x1b0\x1b-1"\n}\n'
            # animated props (models/test/hinge.mdl from tools/make_test_model.py; skipped when the model is not mounted)
            '{\n"classname" "prop_dynamic"\n"targetname" "rf_hinge"\n"model" "models/test/hinge.mdl"\n"origin" "700 420 0"\n"DefaultAnim" "idle"\n}\n'
            '{\n"classname" "prop_dynamic"\n"targetname" "rf_hinge2"\n"model" "models/test/hinge.mdl"\n"origin" "780 420 0"\n"body" "1"\n"DefaultAnim" "idle"\n}\n'
            '{\n"classname" "prop_testchamber_door"\n"targetname" "rf_hdoor"\n"model" "models/test/hinge.mdl"\n"origin" "700 250 0"\n}\n'
            '{\n"classname" "logic_auto"\n"OnMapSpawn" "rf_relay,Trigger,,0,-1"\n}\n'
            '{\n"classname" "logic_relay"\n"targetname" "rf_relay"\n"OnTrigger" "rf_relay,FireUser1,,0.5,-1"\n}\n')
    return b, models, ents.encode() + b"\0"


def pakfile_zip():
    bio = io.BytesIO()
    with zipfile.ZipFile(bio, "w", zipfile.ZIP_STORED) as z:
        z.writestr("materials/maps/rf_test_chamber/rftest/patched_wall.vmt",
                   '"Patch"\n{\n\t"include" "materials/rftest/white_panel.vmt"\n'
                   '\t"replace"\n\t{\n\t\t"$basetexture" "rftest/black_metal"\n\t}\n}\n')
    return bio.getvalue()


def write_bsp():
    b, models, ents = build_map()
    P = lambda f, *a: struct.pack(f, *a)
    lumps = {0: ents, 8: bytes(b.lighting), 53: bytes(b.lighting), 40: pakfile_zip()}
    lumps[1] = b"".join(P("<3ffi", *n, d, t) for n, d, t in b.planes)
    lumps[2] = b"".join(P("<3fiiiii", *r, s, w, h, w, h) for r, s, w, h in b.texdata)
    lumps[3] = b"".join(P("<3f", *v) for v in b.verts)
    lumps[12] = b"".join(P("<2H", *e) for e in b.edges)
    lumps[13] = b"".join(P("<i", s) for s in b.surfedges)
    lumps[6] = b"".join(P("<8f8fii", *t[0], *t[1], *t[2], *t[3], t[4], t[5]) for t in b.texinfos)
    fl = b""
    for f in b.faces:
        fl += P("<HBBihhhh4BifiiiiiHHI", f["plane"], 0, 0, f["first"], f["ne"], f["ti"],
                f["disp"], -1, *f["styles"], f["lofs"], f["area"], *f["mins"], *f["size"], 0, 0, 0, 0)
    lumps[7] = fl
    lumps[14] = b"".join(P("<9fiii", *m[0], *m[1], *m[2], m[3], m[4], m[5]) for m in models)
    lumps[18] = b"".join(P("<iii", *br) for br in b.brushes)
    lumps[19] = b"".join(P("<HhhBB", *s) for s in b.sides)
    di = b""
    for d in b.dispinfo:
        s = P("<3fiiiifiH2xii", *d["start"], d["vstart"], 0, 3, 0, 0.0, SOLID, d["face"], 0, 0)
        # layout: startPos(12) vstart tri power minTess(16) smoothing(4) contents(4) mapface(2) pad(2) 2 ints
        di += s + b"\0" * (176 - len(s))
    lumps[26] = di
    lumps[33] = b"".join(P("<5f", *v) for v in b.dispverts)
    lumps[43], lumps[44] = bytes(b.strdata), b"".join(P("<i", o) for o in b.strtab)
    pos, entries, body = 1036, [], b""
    for i in range(64):
        data = lumps.get(i, b"")
        if not data:
            entries.append(P("<iii4s", 0, 0, 0, b"\0" * 4))
            continue
        entries.append(P("<iii4s", pos, len(data), 0, b"\0" * 4))
        pad = (-len(data)) % 4
        body += data + b"\0" * pad
        pos += len(data) + pad
    return b"VBSP" + P("<i", 21) + b"".join(entries) + P("<i", 1) + body


# --------------------------------------------------------------- self check
STRUCT = {1: 20, 2: 32, 3: 12, 6: 72, 7: 56, 12: 4, 13: 4, 14: 48, 18: 12, 19: 8,
          26: 176, 33: 20}


def self_check(path):
    d = open(path, "rb").read()
    assert d[:4] == b"VBSP" and struct.unpack_from("<i", d, 4)[0] == 21
    L = {}
    for i in range(64):
        o, n, v = struct.unpack_from("<iii", d, 8 + i * 16)
        L[i] = d[o:o + n] if n else b""
        if n:
            assert o >= 1036 and o % 4 == 0 and o + n <= len(d), "lump %d placement" % i
    for i, sz in STRUCT.items():
        assert len(L[i]) % sz == 0 and len(L[i]) > 0, "lump %d size %d !%% %d" % (i, len(L[i]), sz)
    assert struct.calcsize("<HBBihhhh4BifiiiiiHHI") == 56 and struct.calcsize("<8f8fii") == 72
    assert L[8] == L[53] and len(L[8]) % 4 == 0
    planes = [struct.unpack_from("<4fi", L[1], i * 20) for i in range(len(L[1]) // 20)]
    verts = [struct.unpack_from("<3f", L[3], i * 12) for i in range(len(L[3]) // 12)]
    edges = [struct.unpack_from("<2H", L[12], i * 4) for i in range(len(L[12]) // 4)]
    sedges = struct.unpack("<%di" % (len(L[13]) // 4), L[13])
    nf = len(L[7]) // 56
    for fi in range(nf):
        f = struct.unpack_from("<HBBihhhh4BifiiiiiHHI", L[7], fi * 56)
        pl, first, ne = planes[f[0]], f[3], f[4]
        n, dd = np.array(pl[:3]), pl[3]
        assert ne >= 3
        pts, ends = [], []
        for k in range(ne):
            se = sedges[first + k]
            a, b = edges[abs(se)]
            if se < 0:
                a, b = b, a
            pts.append(np.array(verts[a]))
            ends.append((a, b))
        for k in range(ne):
            assert ends[k][1] == ends[(k + 1) % ne][0], "face %d open loop" % fi
        for p in pts:
            assert abs(float(np.dot(n, p)) - dd) < 0.01, "face %d off plane" % fi
        nrm = sum(np.cross(pts[k], pts[(k + 1) % ne]) for k in range(ne))
        assert np.dot(nrm, n) < 0, "face %d not clockwise from front" % fi
        styles, lofs = f[8:12], f[12]
        if styles[0] != 255:
            cnt = (f[16] + 1) * (f[17] + 1)
            assert 0 <= lofs and lofs + cnt * 4 <= len(L[8]), "face %d lightmap range" % fi
    # brushes: outward planes, point inside has dot(n,p)-d<0 for all sides
    for i in range(len(L[18]) // 12):
        fs, ns, _ = struct.unpack_from("<iii", L[18], i * 12)
        assert ns >= 6
        for s in range(fs, fs + ns):
            pn = struct.unpack_from("<HhhBB", L[19], s * 8)[0]
            assert pn < len(planes)
    # dispinfo
    di = struct.unpack_from("<3fiiiifiH", L[26], 0)
    assert di[5] == 3 and di[9] < nf and len(L[33]) // 20 == 81
    # pakfile + string table
    z = zipfile.ZipFile(io.BytesIO(L[40]))
    assert z.namelist() == ["materials/maps/rf_test_chamber/rftest/patched_wall.vmt"]
    names = [L[43][o:L[43].index(b"\0", o)].decode()
             for o in struct.unpack("<%di" % (len(L[44]) // 4), L[44])]
    assert len(names) == len(L[2]) // 32
    assert L[0].endswith(b"\0") and b"info_player_start" in L[0]
    print("BSP OK: %d faces, %d planes, %d verts, %d edges, %d brushes, %d texinfos, "
          "lighting %d B, %d bytes" % (nf, len(planes), len(verts), len(edges),
                                       len(L[18]) // 12, len(L[6]) // 72, len(L[8]), len(d)))
    print("materials:", names)


# --------------------------------------------------------------------- main
def vmt(shader, **kv):
    s = '"%s"\n{\n' % shader
    for k, v in kv.items():
        s += '\t"%s" "%s"\n' % (k.replace("_", "$", 1) if k.startswith("_") else k, v)
    return (s + "}\n").encode()


def main(out):
    root = os.path.join(out, "TestInstall", "Portal 2")
    p2 = os.path.join(root, "portal2")
    for dd in (p2, os.path.join(p2, "maps"), os.path.join(root, "bin")):
        os.makedirs(dd, exist_ok=True)
    bsp = write_bsp()
    wp = make_vtf(tex_white_panel(), "DXT1", 2)
    bm = make_vtf(tex_black_metal(), "BGRA8888", 4, resources=True)
    fl = make_vtf(tex_floor(), "DXT5", 5, resources=True, flags=0x2000)
    gl = make_vtf(tex_glass(), "RGBA8888", 2, flags=0x2000)
    vm = lambda s: s.encode()
    entries = [
        ("maps/rf_test_chamber.bsp", bsp, None),
        ("materials/rftest/white_panel.vmt", vm('"LightmappedGeneric"\n{\n\t"$basetexture" "rftest/white_panel"\n\t"$surfaceprop" "metal"\n}\n'), None),
        ("materials/rftest/white_panel.vtf", wp, None),
        ("materials/rftest/black_metal.vmt", vm('"LightmappedGeneric"\n{\n\t"$basetexture" "rftest/black_metal"\n\t"%noportal" "1"\n}\n'), None),
        ("materials/rftest/black_metal.vtf", bm, 0),  # archive file, not embedded
        ("materials/rftest/floor.vmt", vm('"Patch"\n{\n\t"include" "materials/rftest/white_panel.vmt"\n\t"replace"\n\t{\n\t\t"$basetexture" "rftest/floor"\n\t}\n}\n'), 0),
        ("materials/rftest/floor.vtf", fl, None),
        ("materials/rftest/glass.vmt", vm('"UnlitGeneric"\n{\n\t"$basetexture" "rftest/glass"\n\t"$translucent" "1"\n}\n'), None),
        ("materials/rftest/glass.vtf", gl, None),
        ("materials/tools/toolsnodraw.vmt", vm('"LightmappedGeneric"\n{\n\t"$basetexture" "dev/dev_blendmeasure"\n\t"%compilenodraw" "1"\n}\n'), None),
        ("materials/rftest/blend_disp.vmt", vm('"WorldVertexTransition"\n{\n\t"$basetexture" "rftest/floor"\n\t"$basetexture2" "rftest/black_metal"\n}\n'), None),
    ]
    dirb, arch = build_vpk(entries)
    assert read_vpk(dirb, arch)["maps/rf_test_chamber.bsp"] == bsp
    files = {
        "portal2/gameinfo.txt": b'"GameInfo"\n{\n\tgame "Test"\n\tFileSystem\n\t{\n\t\tSearchPaths\n\t\t{\n\t\t\tGame\tportal2\n\t\t}\n\t}\n}\n',
        "portal2/pak01_dir.vpk": dirb,
        "portal2/pak01_000.vpk": arch[0],
        "portal2/maps/rf_test_loose.bsp": bsp,
        "bin/engine.dll": b"MZ" + bytes(range(256)) * 4,
    }
    for rel, data in files.items():
        with open(os.path.join(root, rel), "wb") as f:
            f.write(data)
    zp = os.path.join(out, "test_install.zip")
    with zipfile.ZipFile(zp, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("__MACOSX/._x", b"\0\x05\x16\x07junk")
        for rel, data in files.items():
            z.writestr("TestInstall/Portal 2/" + rel, data)
    self_check(os.path.join(p2, "maps", "rf_test_loose.bsp"))
    vp = read_vpk(open(os.path.join(p2, "pak01_dir.vpk"), "rb").read(),
                  {0: open(os.path.join(p2, "pak01_000.vpk"), "rb").read()})
    print("VPK entries:", sorted(vp))
    print("wrote", root, "and", zp)
    print("player start: origin 512 384 0, angles 0 90 0 (center of floor, facing +Y)")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: make_test_install.py OUTDIR")
    main(sys.argv[1])
