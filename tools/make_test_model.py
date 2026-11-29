#!/usr/bin/env python3
"""Write a procedural test model set (.mdl v49 / .vvd / .dx90.vtx) for Refract's loader tests.
Usage: make_test_model.py OUTDIR   (writes OUTDIR/models/test/box.* and box2.*, plus materials/test/*.vmt)
Original shape: a beveled box 32x32x48 with 2 materials; box2 = same with 2 bones."""
import os, struct, sys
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

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "/tmp/refract_test_model"
    d = os.path.join(out, "models", "test"); os.makedirs(d, exist_ok=True)
    md = os.path.join(out, "materials", "models", "test"); os.makedirs(md, exist_ok=True)
    for name, two in (("box", False), ("box2", True)):
        mdl, vvd, vtx = build(two)
        for ext, data in ((".mdl", mdl), (".vvd", vvd), (".dx90.vtx", vtx)):
            with open(os.path.join(d, name + ext), "wb") as f: f.write(data)
    for v in ("box_top", "box_side"):
        with open(os.path.join(md, v + ".vmt"), "w") as f:
            f.write('"VertexLitGeneric"\n{\n\t"$basetexture" "models/test/%s"\n}\n' % v)
    print(out)

if __name__ == "__main__":
    main()
