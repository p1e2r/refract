#!/usr/bin/env python3
"""Refract gels + turrets test map generator (MIT). ORIGINAL synthetic content only (no Valve data).

Builds the BSP v21 map `rf_test_gels` with the BSP helpers of make_test_install.py / make_test_elements.py (imported as
modules, not modified) and writes it as a loose map into an existing synthetic install, then refreshes the install zip
(the other synthetic maps stay in it, it is re-zipped from the TestInstall tree):

    tools/make_test_gels.py FIXTUREDIR            # e.g. /home/claude/fixture

  FIXTUREDIR/TestInstall/Portal 2/portal2/maps/rf_test_gels.bsp
  FIXTUREDIR/test_install.zip

Layout (Source units; floor z=0; room 2048 x 1024 x 384; worldspawn "paintinmap" 1):
  player start        (128, 512, 0) facing +x
  rf_spray_blue       (420, 200, 300) pointing down: repulsion gel puddle around (420, 200); cube rf_cube at (300, 330) above it
  rf_spray_orange     (800, 500, 300) pointing down: propulsion gel (runway along +x)
  rf_spray_white      (1850, 512, 84) pointing +x at the black (%noportal) east wall (y 256..768): conversion gel
  rf_spray_wet        (1400, 200, 250) pointing down onto a water volume (x 1300..1500, y 100..300, z 0..64): blobs are washed away
  rf_spray_fizz       (1100, 700, 100) pointing +x through the fizzler rf_fizz (x 1190..1210, y 600..800): blobs die in it
  rf_turret           (1700, 200, 0) facing -x: sees the player in the open; rf_turret2 (1700, 800, 0) is behind a divider wall
  rf_turret3          (1650, 450, 0) inside the (disabled) fizzler rf_fizz2: Enable it to dissolve the turret
"""
import importlib.util
import os
import struct
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


mti = load("make_test_install")
mte = load("make_test_elements")
import numpy as np  # noqa: E402  (after the module loads, same dependency as make_test_install)

X, Y, Z = 2048.0, 1024.0, 384.0
DIVIDER = ((1500.0, 640.0, 0.0), (1516.0, Y, Z))
FIZZ = ((1190.0, 600.0, 0.0), (1210.0, 800.0, Z))
FIZZ2 = ((1620.0, 420.0, 0.0), (1680.0, 480.0, 100.0))
WATER = ((1300.0, 100.0, 0.0), (1500.0, 300.0, 64.0))
CONTENTS_WATER = 0x20
LIGHTS = [(300, 256, 320), (300, 768, 320), (800, 256, 320), (800, 768, 320), (1300, 256, 320), (1300, 768, 320),
          (1800, 256, 320), (1800, 768, 320), (1024, 512, 360)]


def shade_multi(pos, n):
    r = g = b = 0.0
    for lp in LIGHTS:
        d = np.array(lp, dtype=float) - pos
        dist = max(float(np.linalg.norm(d)), 1.0)
        lam = max(0.0, float(np.dot(n, d / dist)))
        k = 0.8 * lam / (1.0 + (dist / 420.0) ** 2)
        r += k * 1.0
        g += k * 0.95
        b += k * 0.88
    return (0.06 * 0.9 + r, 0.06 * 0.95 + g, 0.06 * 1.1 + b)


def water_brush(b, mn, mx):
    first = len(b.sides)
    ti = b.texinfo(2, "nodraw")
    for ax in range(3):
        for sign, c in ((1, mx[ax]), (-1, mn[ax])):
            b.sides.append((b.plane(ax, sign, c), ti, -1, 0, 0))
    b.brushes.append((first, 6, CONTENTS_WATER))


def build():
    mti.shade = shade_multi
    b = mti.Bsp()
    white = lambda *a: "white"
    # east wall: the middle (y 256..768) is the black no-portal material; conversion gel makes it portalable
    east = lambda a0, a1, b0, b1: "black" if 256.0 <= a0 and a1 <= 768.0 else "white"
    b.surface(2, 1, 0.0, [0, X], [0, Y], lambda *a: "floor")
    b.surface(2, -1, Z, [0, X], [0, Y], white)
    b.surface(1, 1, 0.0, [0, X], [0, Z], white)
    b.surface(1, -1, Y, [0, X], [0, Z], white)
    b.surface(0, 1, 0.0, [0, Y], [0, Z], white)
    b.surface(0, -1, X, [0, Y], [0, Z], east)
    mte.box_faces(b, DIVIDER[0], DIVIDER[1], "white")
    n_world = len(b.faces)
    boxes = [((-16, -16, -16), (X + 16, Y + 16, 0)), ((-16, -16, Z), (X + 16, Y + 16, Z + 16)),
             ((-16, -16, -16), (0, Y + 16, Z + 16)), ((X, -16, -16), (X + 16, Y + 16, Z + 16)),
             ((0, -16, -16), (X, 0, Z + 16)), ((0, Y, -16), (X, Y + 16, Z + 16)), DIVIDER]
    for mn, mx in boxes:
        b.box_brush(mn, mx)
    water_brush(b, WATER[0], WATER[1])
    models = [((-16, -16, -16), (X + 16, Y + 16, Z + 16), (0, 0, 0), 0, 0, n_world),
              (FIZZ[0], FIZZ[1], (0, 0, 0), 0, n_world, 0),
              (FIZZ2[0], FIZZ2[1], (0, 0, 0), 0, n_world, 0)]

    def ent(**kv):
        s = "{\n"
        for k, v in kv.items():
            if k.startswith("out_"):
                s += '"%s" "%s"\n' % (k[4:], v.replace(",", "\x1b"))
            else:
                s += '"%s" "%s"\n' % (k, v)
        return s + "}\n"
    e = ""
    e += ent(classname="worldspawn", paintinmap="1")
    e += ent(classname="info_player_start", origin="128 512 0", angles="0 0 0")
    spray = dict(classname="info_paint_sprayer", start_active="0", blob_spread_angle="4", maxblobcount="150")
    e += ent(targetname="rf_spray_blue", origin="420 200 300", angles="90 0 0", paint_type="0", blobs_per_second="30",
             min_speed="60", max_speed="100", blob_spread_radius="30", **spray)
    e += ent(targetname="rf_spray_orange", origin="800 500 300", angles="90 0 0", paint_type="2", blobs_per_second="40",
             min_speed="60", max_speed="100", blob_spread_radius="70", **spray)
    e += ent(targetname="rf_spray_white", origin="1850 512 84", angles="0 0 0", paint_type="3", blobs_per_second="40",
             min_speed="700", max_speed="800", blob_spread_radius="50", **spray)
    e += ent(targetname="rf_spray_wet", origin="1400 200 250", angles="90 0 0", paint_type="0", blobs_per_second="30",
             min_speed="60", max_speed="100", blob_spread_radius="40", **spray)
    e += ent(targetname="rf_spray_fizz", origin="1100 700 100", angles="0 0 0", paint_type="2", blobs_per_second="30",
             min_speed="500", max_speed="600", blob_spread_radius="20", **spray)
    e += ent(classname="prop_weighted_cube", targetname="rf_cube", origin="300 330 200", angles="0 0 0", CubeType="0")
    e += ent(classname="trigger_portal_cleanser", targetname="rf_fizz", model="*1", origin="0 0 0", spawnflags="1")
    e += ent(classname="trigger_portal_cleanser", targetname="rf_fizz2", model="*2", origin="0 0 0", spawnflags="1",
             StartDisabled="1")
    e += ent(classname="logic_relay", targetname="rf_log")
    for name, org in (("rf_turret", "1700 200 0"), ("rf_turret2", "1700 800 0"), ("rf_turret3", "1650 450 0")):
        e += ent(classname="npc_portal_turret_floor", targetname=name, origin=org, angles="0 180 0", turretrange="1200",
                 out_OnTipped="rf_log,Trigger,,0,-1", out_OnDeath="rf_log,Trigger,,0,-1",
                 out_OnPhysGunPickup="rf_log,Trigger,,0,-1")
    return b, models, (e.encode() + b"\0")


def main(out):
    b, models, ents = build()
    data = mte.write_bsp(b, models, ents)
    maps = os.path.join(out, "TestInstall", "Portal 2", "portal2", "maps")
    os.makedirs(maps, exist_ok=True)
    path = os.path.join(maps, "rf_test_gels.bsp")
    with open(path, "wb") as f:
        f.write(data)
    print("wrote", path, len(data), "bytes,", len(b.faces), "faces,", len(b.brushes), "brushes")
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
        sys.exit("usage: make_test_gels.py FIXTUREDIR")
    main(sys.argv[1])
