#!/usr/bin/env python3
"""Refract test-elements map generator (MIT). ORIGINAL synthetic content only (no Valve data).

Builds the BSP v21 map `rf_test_elements` with the BSP helpers of make_test_install.py (imported as a module) and
writes it as a loose map into an existing synthetic install, then refreshes the install zip:

    tools/make_test_elements.py FIXTUREDIR        # e.g. /home/claude/fixture

  FIXTUREDIR/TestInstall/Portal 2/portal2/maps/rf_test_elements.bsp
  FIXTUREDIR/test_install.zip                     (re-zipped from the TestInstall tree)

Layout (Source units; floor z=0; room 1536 x 1024 x 384; a 128 wide, 256 deep pit at x 640..768):
  player start        (128, 512, 0) facing +x
  laser 1 (starts off) (320, 16, 64) -> +y, passes relay (320, 480), ends in catcher 1 (320, 1020). catcher 1 opens
                       door 1 (x 560, y 100..228), relay opens door 2 (x 560, y 300..428)
  laser 2             (16, 800, 18) -> +x, redirection cube rf_reflect at (300, 800) re-emits +y into catcher 2 (300, 1020)
  laser 3 (starts off) (1100, 16, 100) -> +y, hits the north wall at x=1100 (put a portal pair there), catcher 3 on the
                       west wall (4, 600, 100) receives it when the beam leaves a portal on the east wall going -x
  bridge              prop_wall_projector (636, 512, 2) -> +x over the pit, to the east wall
  funnel              prop_tractor_beam (632, 256, 64) -> +x over the pit (cube rf_fcube / the player ride across)
  faith plate         trigger_catapult x 968..1032, y 768..832 -> info_target rf_target on the platform (1300, 800, 64)
All walls except the pit are portalable (white); pit walls use the no-portal black material.
"""
import importlib.util
import os
import struct
import sys
import zipfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("make_test_install", os.path.join(HERE, "make_test_install.py"))
mti = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mti)

X, Y, Z = 1536.0, 1024.0, 384.0
PIT0, PIT1, PIT_D = 640.0, 768.0, -256.0
PLAT = ((1236.0, 736.0, 0.0), (1364.0, 864.0, 64.0))
DOOR1 = ((560.0, 100.0, 0.0), (576.0, 228.0, 128.0))
DOOR2 = ((560.0, 300.0, 0.0), (576.0, 428.0, 128.0))
TRIG = ((968.0, 768.0, 0.0), (1032.0, 832.0, 32.0))

LIGHTS = [(400, 256, 320), (400, 800, 320), (1000, 256, 320), (1000, 800, 320), (1400, 512, 320), (704, 512, 200)]


def shade_multi(pos, n):
    r = g = b = 0.0
    for lp in LIGHTS:
        d = np.array(lp, dtype=float) - pos
        dist = max(float(np.linalg.norm(d)), 1.0)
        lam = max(0.0, float(np.dot(n, d / dist)))
        k = 0.9 * lam / (1.0 + (dist / 420.0) ** 2)
        r += k * 1.0
        g += k * 0.93
        b += k * 0.82
    return (0.05 * 0.9 + r, 0.05 * 0.95 + g, 0.05 * 1.1 + b)


def box_faces(b, mn, mx, key, top=True):
    """Outward faces of a free-standing box (platform / door slab)."""
    b.face(0, -1, mn[0], mn[1], mx[1], mn[2], mx[2], key)
    b.face(0, 1, mx[0], mn[1], mx[1], mn[2], mx[2], key)
    b.face(1, -1, mn[1], mn[0], mx[0], mn[2], mx[2], key)
    b.face(1, 1, mx[1], mn[0], mx[0], mn[2], mx[2], key)
    if top:
        b.face(2, 1, mx[2], mn[0], mx[0], mn[1], mx[1], key)


def build():
    mti.shade = shade_multi
    b = mti.Bsp()
    white = lambda *a: "white"
    # ---- world (model 0): floor halves, pit, ceiling, four walls (inward-facing)
    b.surface(2, 1, 0.0, [0, PIT0], [0, Y], lambda *a: "floor")
    b.surface(2, 1, 0.0, [PIT1, X], [0, Y], lambda *a: "floor")
    b.surface(2, 1, PIT_D, [PIT0, PIT1], [0, Y], lambda *a: "black")
    b.surface(0, 1, PIT0, [0, Y], [PIT_D, 0], lambda *a: "black")
    b.surface(0, -1, PIT1, [0, Y], [PIT_D, 0], lambda *a: "black")
    b.surface(2, -1, Z, [0, X], [0, Y], white)
    b.surface(1, 1, 0.0, [0, X], [0, Z], white)
    b.surface(1, -1, Y, [0, X], [0, Z], white)
    b.surface(0, 1, 0.0, [0, Y], [0, Z], white)
    b.surface(0, -1, X, [0, Y], [0, Z], white)
    box_faces(b, PLAT[0], PLAT[1], "white")
    n_world = len(b.faces)
    box_faces(b, DOOR1[0], DOOR1[1], "black")
    n_d1 = len(b.faces)
    box_faces(b, DOOR2[0], DOOR2[1], "black")
    n_d2 = len(b.faces)
    boxes = [((-16, -16, -272), (PIT0, Y + 16, 0)), ((PIT1, -16, -272), (X + 16, Y + 16, 0)),
             ((PIT0, -16, -272), (PIT1, Y + 16, PIT_D)),
             ((-16, -16, Z), (X + 16, Y + 16, Z + 16)),
             ((-16, -16, -272), (0, Y + 16, Z)), ((X, -16, -272), (X + 16, Y + 16, Z)),
             ((0, -16, -272), (X, 0, Z)), ((0, Y, -272), (X, Y + 16, Z)),
             (PLAT[0], PLAT[1]), (DOOR1[0], DOOR1[1]), (DOOR2[0], DOOR2[1])]
    for mn, mx in boxes:
        b.box_brush(mn, mx)
    models = [((-16, -16, -272), (X + 16, Y + 16, Z + 16), (0, 0, 0), 0, 0, n_world),
              (DOOR1[0], DOOR1[1], (0, 0, 0), 0, n_world, n_d1 - n_world),
              (DOOR2[0], DOOR2[1], (0, 0, 0), 0, n_d1, n_d2 - n_d1),
              (TRIG[0], TRIG[1], (0, 0, 0), 0, n_d2, 0)]

    def ent(**kv):
        s = "{\n"
        for k, v in kv.items():
            if k.startswith("out_"):   # outputs: out_OnPowered="target,Input,param,delay,refire"
                s += '"%s" "%s"\n' % (k[4:], v.replace(",", "\x1b"))
            else:
                s += '"%s" "%s"\n' % (k, v)
        return s + "}\n"
    e = ""
    e += ent(classname="worldspawn")
    e += ent(classname="info_player_start", origin="128 512 0", angles="0 0 0")
    # -- lasers / catchers / relay / doors
    e += ent(classname="env_portal_laser", targetname="rf_laser1", origin="320 16 64", angles="0 90 0", StartState="1")
    e += ent(classname="prop_laser_relay", targetname="rf_relay1", origin="320 480 0", angles="0 0 0",
             out_OnPowered="rf_door2,Open,,0,-1", out_OnUnpowered="rf_door2,Close,,0,-1")
    e += ent(classname="prop_laser_catcher", targetname="rf_catcher1", origin="320 1020 64", angles="0 -90 0",
             out_OnPowered="rf_door1,Open,,0,-1", out_OnUnpowered="rf_door1,Close,,0,-1")
    e += ent(classname="func_door", targetname="rf_door1", model="*1", origin="0 0 0", movedir="-90 0 0", speed="200", lip="8")
    e += ent(classname="func_door", targetname="rf_door2", model="*2", origin="0 0 0", movedir="-90 0 0", speed="200", lip="8")
    # -- redirection cube
    e += ent(classname="env_portal_laser", targetname="rf_laser2", origin="16 800 18", angles="0 0 0", StartState="0")
    e += ent(classname="prop_weighted_cube", targetname="rf_reflect", origin="300 800 0", angles="0 90 0", CubeType="2")
    e += ent(classname="prop_laser_catcher", targetname="rf_catcher2", origin="300 1020 18", angles="0 -90 0")
    # -- laser through portals
    e += ent(classname="env_portal_laser", targetname="rf_laser3", origin="1100 16 100", angles="0 90 0", StartState="1")
    e += ent(classname="prop_laser_catcher", targetname="rf_catcher3", origin="4 600 100", angles="0 0 0")
    # -- hard light bridge, funnel, faith plate
    e += ent(classname="prop_wall_projector", targetname="rf_bridge", origin="636 512 2", angles="0 0 0")
    e += ent(classname="prop_tractor_beam", targetname="rf_funnel", origin="632 256 64", angles="0 0 0", linearForce="250")
    e += ent(classname="prop_weighted_cube", targetname="rf_fcube", origin="500 256 0", angles="0 0 0", CubeType="0")
    e += ent(classname="prop_weighted_cube", targetname="rf_pcube", origin="400 600 0", angles="0 0 0", CubeType="0")
    e += ent(classname="info_target", targetname="rf_target", origin="1300 800 64")
    e += ent(classname="trigger_catapult", targetname="rf_plate", model="*3", origin="0 0 0", spawnflags="9",
             playerSpeed="200", physicsSpeed="200", launchTarget="rf_target", useExactVelocity="0",
             out_OnCatapulted="rf_plate_log,Trigger,,0,-1")
    e += ent(classname="logic_relay", targetname="rf_plate_log")
    return b, models, (e.encode() + b"\0")


def write_bsp(b, models, ents):
    P = lambda f, *a: struct.pack(f, *a)
    lumps = {0: ents, 8: bytes(b.lighting), 53: bytes(b.lighting)}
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


def main(out):
    b, models, ents = build()
    data = write_bsp(b, models, ents)
    maps = os.path.join(out, "TestInstall", "Portal 2", "portal2", "maps")
    os.makedirs(maps, exist_ok=True)
    path = os.path.join(maps, "rf_test_elements.bsp")
    with open(path, "wb") as f:
        f.write(data)
    print("wrote", path, len(data), "bytes,", len(b.faces), "faces,", len(b.brushes), "brushes")
    # refresh the install zip from the TestInstall tree (keeps the __MACOSX junk entry the importer must ignore)
    zp = os.path.join(out, "test_install.zip")
    root = os.path.join(out, "TestInstall")
    with zipfile.ZipFile(zp, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("__MACOSX/._x", b"\0\x05\x16\x07junk")
        for dp, _, fns in sorted(os.walk(root)):
            for fn in sorted(fns):
                full = os.path.join(dp, fn)
                z.write(full, os.path.relpath(full, out))
    print("wrote", zp)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: make_test_elements.py FIXTUREDIR")
    main(sys.argv[1])
