#!/usr/bin/env python3
"""Builds a tiny *synthetic* particle test pack (no Valve data): original procedural binary-DMX .pcf files,
SpriteCard materials and procedural sprite VTFs (one with a sprite-sheet resource), plus the particle manifests.

    tools/make_test_particles.py OUTDIR [--encoding 2..5]

OUTDIR/particles/particles_manifest.txt        -> particles/rf_test.pcf
OUTDIR/maps/rf_test_chamber_particles.txt      -> particles/rf_test_map.pcf (map-only system)
OUTDIR/particles/rf_test_v{2,3,4,5}.pcf        -> the same definitions in every binary encoding (unit tests)
OUTDIR/materials/particle/rf_*.vmt/.vtf        -> spark glow, smoke puff, 4x2 animated sheet

Mount it next to a test install:  refract --mount OUTDIR --map rf_test_chamber
Systems: rf_spark_fountain (+ child rf_spark_glow), rf_smoke_puff, rf_loop_trail (+ child rf_trail_sprites),
rf_noise_embers, rf_map_only.
"""
import argparse
import os
import struct
import uuid

import numpy as np

# ---------------------------------------------------------------------------------------------- binary DMX writer
T_ELEMENT, T_INT, T_FLOAT, T_BOOL, T_STRING, T_BINARY, T_TIME, T_COLOR, T_VEC2, T_VEC3, T_VEC4, T_QANGLE, T_QUAT, T_MATRIX = range(1, 15)
ARRAY = 14


class Element:
    _n = 0

    def __init__(self, etype, name, **attrs):
        Element._n += 1
        self.type, self.name = etype, name
        self.guid = uuid.UUID(int=(0x5246 << 112) | Element._n).bytes   # deterministic ids
        self.attrs = []   # (name, type, value, is_array)
        for k, v in attrs.items():
            self.set(k.replace("__", " "), v)

    def set(self, name, v, t=None, array=False):
        if isinstance(v, tuple) and len(v) == 2 and isinstance(v[0], str):   # color(...) / vec3(...) helpers
            t, v = {"color": T_COLOR, "vec3": T_VEC3}[v[0]], v[1]
        if t is None:
            t, array = infer(v)
        self.attrs.append((name, t, v, array))
        return self


def infer(v):
    if isinstance(v, Element) or v is None:
        return T_ELEMENT, False
    if isinstance(v, bool):
        return T_BOOL, False
    if isinstance(v, int):
        return T_INT, False
    if isinstance(v, float):
        return T_FLOAT, False
    if isinstance(v, str):
        return T_STRING, False
    if isinstance(v, list) and all(isinstance(x, Element) for x in v):
        return T_ELEMENT, True
    raise TypeError(f"give an explicit type for {v!r}")


def color(r, g, b, a=255):
    return ("color", (r, g, b, a))


def vec3(x, y, z):
    return ("vec3", (float(x), float(y), float(z)))


def collect(root):
    order, seen = [], set()

    def walk(e):
        if e is None or id(e) in seen:
            return
        seen.add(id(e))
        order.append(e)
        for _, t, v, arr in e.attrs:
            if t == T_ELEMENT:
                for c in (v if arr else [v]):
                    walk(c)
    walk(root)
    return order


def write_dmx(root, version, fmt="pcf", fmt_version=2):
    """Binary DMX encoding 2..5 (layout per the public format description)."""
    assert 2 <= version <= 5
    elems = collect(root)
    index = {id(e): i for i, e in enumerate(elems)}
    strings, sidx = [], {}

    def s(x):
        if x not in sidx:
            sidx[x] = len(strings)
            strings.append(x)
        return sidx[x]
    for e in elems:   # dictionary: types, attribute names; v4+: element names + scalar string values
        s(e.type)
        if version >= 4:
            s(e.name)
        for n, t, v, arr in e.attrs:
            s(n)
            if version >= 4 and t == T_STRING and not arr:
                s(v)
    idx = (lambda i: struct.pack("<i", i)) if version >= 5 else (lambda i: struct.pack("<H", i))
    cstr = lambda x: x.encode() + b"\0"
    out = bytearray(f"<!-- dmx encoding binary {version} format {fmt} {fmt_version} -->\n".encode() + b"\0")
    out += struct.pack("<i" if version >= 4 else "<h", len(strings))
    for x in strings:
        out += cstr(x)
    out += struct.pack("<i", len(elems))
    for e in elems:
        out += idx(s(e.type))
        out += idx(s(e.name)) if version >= 4 else cstr(e.name)
        out += e.guid

    def value(t, v, in_array):
        if t == T_ELEMENT:
            return struct.pack("<i", -1 if v is None else index[id(v)])
        if t == T_INT:
            return struct.pack("<i", v)
        if t == T_FLOAT:
            return struct.pack("<f", v)
        if t == T_BOOL:
            return bytes([1 if v else 0])
        if t == T_STRING:
            return idx(s(v)) if version >= 4 and not in_array else cstr(v)
        if t == T_BINARY:
            return struct.pack("<i", len(v)) + bytes(v)
        if t == T_TIME:
            return struct.pack("<i", int(round(v * 10000)))
        if t == T_COLOR:
            return bytes(v)
        n = {T_VEC2: 2, T_VEC3: 3, T_VEC4: 4, T_QANGLE: 3, T_QUAT: 4, T_MATRIX: 16}[t]
        return struct.pack(f"<{n}f", *v)
    for e in elems:
        out += struct.pack("<i", len(e.attrs))
        for n, t, v, arr in e.attrs:
            out += idx(s(n)) + bytes([t + (ARRAY if arr else 0)])
            if arr:
                out += struct.pack("<i", len(v)) + b"".join(value(t, x, True) for x in v)
            else:
                out += value(t, v, False)
    return bytes(out)


# ---------------------------------------------------------------------------------------------- particle systems
def op(fn, **params):
    e = Element("DmeParticleOperator", fn, functionName=fn)
    for k, v in params.items():
        e.set(k.replace("__", " "), v)
    return e


def system(name, material, emitters, initializers, operators, renderers, children=(), **extra):
    e = Element("DmeParticleSystemDefinition", name)
    e.set("max_particles", extra.pop("max_particles", 200))
    e.set("initial_particles", extra.pop("initial_particles", 0))
    e.set("material", material)
    e.set("color", extra.pop("color", color(255, 255, 255, 255)))
    e.set("radius", float(extra.pop("radius", 5.0)))
    for k, v in extra.items():
        e.set(k.replace("__", " "), v)
    e.set("emitters", list(emitters)).set("initializers", list(initializers))
    e.set("operators", list(operators)).set("renderers", list(renderers))
    e.set("children", [Element("DmeParticleChild", c.name, child=c, delay=float(d)) for c, d in children])
    return e


def definitions():
    glow = system("rf_spark_glow", "particle/rf_spark.vmt",
                  [op("emit_continuously", emission_rate=14.0)],
                  [op("Lifetime Random", lifetime_min=0.25, lifetime_max=0.35),
                   op("Radius Random", radius_min=22.0, radius_max=30.0),
                   op("Color Random", color1=color(255, 210, 120), color2=color(255, 170, 90)),
                   op("Position Modify Offset Random", **{"offset min": vec3(0, 0, 2), "offset max": vec3(0, 0, 6)})],
                  [op("Lifespan Decay"), op("Alpha Fade In Simple", **{"proportional fade in time": 0.3}),
                   op("Alpha Fade Out Simple", **{"proportional fade out time": 0.5}),
                   op("Oscillate Scalar", **{"oscillation field": 3, "oscillation rate min": 4.0, "oscillation rate max": 8.0,
                                            "oscillation frequency min": 3.0, "oscillation frequency max": 5.0})],
                  [op("render_animated_sprites")], max_particles=16)
    fountain = system("rf_spark_fountain", "particle/rf_spark.vmt",
                      [op("emit_continuously", emission_rate=150.0)],
                      [op("Position Within Sphere Random", distance_max=3.0,
                          speed_in_local_coordinate_system_min=vec3(-70, -70, 300),
                          speed_in_local_coordinate_system_max=vec3(70, 70, 420)),
                       op("Lifetime Random", lifetime_min=1.1, lifetime_max=1.6),
                       op("Color Random", color1=color(255, 230, 140), color2=color(255, 150, 60)),
                       op("Radius Random", radius_min=1.2, radius_max=2.2),
                       op("Trail Length Random", length_min=0.03, length_max=0.06)],
                      [op("Movement Basic", gravity=vec3(0, 0, -600), drag=0.01),
                       op("Lifespan Decay"),
                       op("Alpha Fade Out Random", **{"fade out time min": 0.3, "fade out time max": 0.5}),
                       op("Color Fade", color_fade=color(255, 60, 20), fade_start_time=0.3, fade_end_time=1.0),
                       op("Cull when crossing plane", **{"Cull plane offset": -1.0, "Plane Normal": vec3(0, 0, 1)}),
                       op("rf procedural nonsense operator")],   # unknown on purpose: logged once
                      [op("render_sprite_trail", **{"max length": 40.0, "min length": 2.0})],
                      children=[(glow, 0.0)], max_particles=400)
    smoke = system("rf_smoke_puff", "particle/rf_smoke.vmt",
                   [op("emit_instantaneously", num_to_emit=36)],
                   [op("Position Within Sphere Random", distance_max=18.0, speed_min=15.0, speed_max=55.0),
                    op("Lifetime Random", lifetime_min=2.2, lifetime_max=3.2),
                    op("Radius Random", radius_min=14.0, radius_max=22.0),
                    op("Rotation Random"),
                    op("Rotation Speed Random", rotation_speed_random_min=-40.0, rotation_speed_random_max=40.0),
                    op("Alpha Random", alpha_min=150, alpha_max=220),
                    op("Color Random", color1=color(150, 150, 160), color2=color(210, 205, 200)),
                    op("Velocity Noise", **{"output minimum": vec3(-20, -20, 0), "output maximum": vec3(20, 20, 30)})],
                   [op("Movement Basic", gravity=vec3(0, 0, 25), drag=0.04),
                    op("Radius Scale", radius_start_scale=1.0, radius_end_scale=2.6),
                    op("Alpha Fade and Decay", start_fade_in_time=0.0, end_fade_in_time=0.15,
                       start_fade_out_time=0.45, end_fade_out_time=1.0),
                    op("Rotation Basic")],
                   [op("render_animated_sprites")], max_particles=64)
    sprites = system("rf_trail_sprites", "particle/rf_sheet.vmt",
                     [op("emit_continuously", emission_rate=6.0)],
                     [op("Position Within Sphere Random", control_point_number=1, distance_max=40.0, speed_min=10.0, speed_max=30.0),
                      op("Lifetime Random", lifetime_min=1.6, lifetime_max=2.0),
                      op("Radius Random", radius_min=9.0, radius_max=12.0),
                      op("Sequence Random", sequence_min=0, sequence_max=1)],
                     [op("Movement Basic"), op("Lifespan Decay"),
                      op("Alpha Fade In Random", **{"fade in time min": 0.1, "fade in time max": 0.2}),
                      op("Alpha Fade Out Random", **{"fade out time min": 0.2, "fade out time max": 0.3})],
                     [op("render_animated_sprites", animation_fit_lifetime=True)], max_particles=24)
    trail = system("rf_loop_trail", "particle/rf_rope.vmt",
                   [op("emit_continuously", emission_rate=50.0)],
                   [op("Position Within Sphere Random", speed_in_local_coordinate_system_min=vec3(0, 0, 100),
                       speed_in_local_coordinate_system_max=vec3(0, 0, 100)),
                    op("Lifetime Random", lifetime_min=1.2, lifetime_max=1.2),
                    op("Radius Random", radius_min=3.0, radius_max=3.0),
                    op("Color Random", color1=color(80, 200, 255), color2=color(120, 160, 255))],
                   [op("Set Control Point Positions", **{"First Control Point Number": 1,
                                                         "First Control Point Location": vec3(0, 0, 60),
                                                         "Second Control Point Number": 2,
                                                         "Second Control Point Location": vec3(0, 0, 120),
                                                         "Third Control Point Number": 3, "Fourth Control Point Number": 4}),
                    op("Oscillate Vector", **{"oscillation field": 0, "oscillation rate min": vec3(300, 200, 0),
                                             "oscillation rate max": vec3(300, 200, 0),
                                             "oscillation frequency min": vec3(0.8, 0.4, 1), "oscillation frequency max": vec3(0.8, 0.4, 1),
                                             "start/end proportional": False, "end time min": 100.0, "end time max": 100.0}),
                    op("Movement Basic"),
                    op("Movement Lock to Control Point"),
                    op("Lifespan Decay"),
                    op("Alpha Fade Out Simple", **{"proportional fade out time": 0.6})],
                   [op("render_rope", texel_size=1.0, texture_scroll_rate=40.0)],
                   children=[(sprites, 0.25)], max_particles=80)
    embers = system("rf_noise_embers", "particle/rf_spark.vmt",
                    [op("emit_noise", **{"emission minimum": 5.0, "emission maximum": 40.0, "time noise coordinate scale": 2.0})],
                    [op("Position Within Box Random", min=vec3(-40, -40, 0), max=vec3(40, 40, 8)),
                     op("Velocity Random", speed_in_local_coordinate_system_min=vec3(-10, -10, 40),
                        speed_in_local_coordinate_system_max=vec3(10, 10, 90)),
                     op("Lifetime Random", lifetime_min=1.0, lifetime_max=2.0),
                     op("Remap Initial Scalar", **{"input field": 8, "input minimum": 0.0, "input maximum": 2.0,
                                                  "output field": 3, "output minimum": 2.0, "output maximum": 6.0}),
                     op("Alpha Random", alpha_min=120, alpha_max=255),
                     op("Color Random", color1=color(255, 120, 40), color2=color(255, 200, 80))],
                    [op("Movement Basic", drag=0.02), op("Lifespan Decay"),
                     op("Lifespan Minimum Velocity Decay", **{"minimum velocity": 2.0}),
                     op("Rotation Spin Roll", spin_rate_degrees=90.0),
                     op("Alpha Fade In Random", **{"fade in time min": 0.1, "fade in time max": 0.3})],
                    [op("render_screen_velocity_rotate", forward_angle=-90.0)], max_particles=120)
    return [fountain, glow, smoke, trail, sprites, embers]


def root_of(defs):
    return Element("DmElement", "untitled", particleSystemDefinitions=defs)


# ---------------------------------------------------------------------------------------------- textures
def vtf_rgba(rgba, sheet=None, clamp=True):
    """VTF 7.3, RGBA8888, full mip chain, no thumbnail; optional sprite-sheet resource (tag 0x10)."""
    h, w = rgba.shape[:2]
    mips = [rgba.astype(np.float32)]
    while mips[-1].shape[0] > 1 or mips[-1].shape[1] > 1:
        m = mips[-1]
        m = m[: m.shape[0] // 2 * 2 or 1, : m.shape[1] // 2 * 2 or 1]
        if m.shape[0] > 1:
            m = (m[0::2] + m[1::2]) / 2
        if m.shape[1] > 1:
            m = (m[:, 0::2] + m[:, 1::2]) / 2
        mips.append(m)
    high = b"".join(np.clip(m + 0.5, 0, 255).astype(np.uint8).tobytes() for m in reversed(mips))
    nres = 2 if sheet is not None else 1
    hdr_size = 80 + 8 * nres
    flags = (0x4 | 0x8 if clamp else 0) | 0x2000   # clamp s/t, eight-bit alpha
    hdr = b"VTF\0" + struct.pack("<IIIHHIHH", 7, 3, hdr_size, w, h, flags, 1, 0)
    hdr += b"\0" * 4 + struct.pack("<3f", 0.5, 0.5, 0.5) + b"\0" * 4 + struct.pack("<f", 1.0)
    hdr += struct.pack("<iBiBBH", 0, len(mips), -1, 0, 0, 1)
    hdr += b"\0" * 3 + struct.pack("<I", nres) + b"\0" * 8
    data_off = hdr_size
    body = b""
    if sheet is not None:
        hdr += b"\x10\0\0\0" + struct.pack("<I", data_off)
        body += struct.pack("<I", len(sheet)) + sheet
    hdr += b"\x30\0\0\0" + struct.pack("<I", data_off + len(body))
    assert len(hdr) == hdr_size
    return hdr + body + high


def sheet_resource(seqs):
    """seqs: list of (clamp, [(duration, (u0, v0, u1, v1)), ...]). Version 0 (one image per frame)."""
    out = struct.pack("<ii", 0, len(seqs))
    for num, (clamp, frames) in enumerate(seqs):
        out += struct.pack("<iii", num, 1 if clamp else 0, len(frames))
        for dur, r in frames:
            out += struct.pack("<f4f", dur, *r)
    return out


def tex_spark(n=64):
    y, x = (np.mgrid[0:n, 0:n] + 0.5) / n * 2 - 1
    r2 = x * x + y * y
    core = np.exp(-r2 * 9.0)
    halo = np.exp(-r2 * 3.0) * 0.45
    v = np.clip(core + halo, 0, 1)
    rgb = 255 * np.stack([v, v, v], -1)
    return np.concatenate([rgb, 255 * v[..., None]], -1)


def value_noise(n, cells, seed):
    rng = np.random.default_rng(seed)
    g = rng.random((cells + 1, cells + 1))
    t = np.linspace(0, cells, n, endpoint=False)
    i = t.astype(int)
    f = t - i
    f = f * f * (3 - 2 * f)
    a = g[i][:, i] * (1 - f)[None, :] + g[i][:, i + 1] * f[None, :]
    b = g[i + 1][:, i] * (1 - f)[None, :] + g[i + 1][:, i + 1] * f[None, :]
    return a * (1 - f)[:, None] + b * f[:, None]


def tex_smoke(n=128):
    y, x = (np.mgrid[0:n, 0:n] + 0.5) / n * 2 - 1
    fall = np.clip(1 - np.sqrt(x * x + y * y), 0, 1) ** 1.5
    nz = sum(value_noise(n, c, 7 + c) / k for c, k in ((4, 1), (8, 2), (16, 4)))
    nz = nz / nz.max()
    a = np.clip(fall * (0.35 + 0.9 * nz), 0, 1)
    shade = 200 + 55 * nz
    return np.stack([shade, shade, shade * 0.98, 255 * a], -1)


def tex_rope(w=32, h=64):
    """Tiles along v (the rope length): soft core across u, bright bands every quarter."""
    y, x = (np.mgrid[0:h, 0:w] + 0.5) / np.array([h, w])[:, None, None]
    core = np.exp(-((x * 2 - 1) / 0.45) ** 2)
    band = 0.55 + 0.45 * np.cos(y * 8 * np.pi) ** 8
    v = np.clip(core * band, 0, 1)
    return np.stack([90 + 165 * v, 200 + 55 * v, 255 * np.ones_like(v), 255 * v], -1)


def tex_sheet(cell=64):
    """4x2 grid: row 0 = sequence 0 (ring growing), row 1 = sequence 1 (rotating 4-point star)."""
    w, h = cell * 4, cell * 2
    img = np.zeros((h, w, 4), np.float32)
    y, x = (np.mgrid[0:cell, 0:cell] + 0.5) / cell * 2 - 1
    r = np.sqrt(x * x + y * y)
    ang = np.arctan2(y, x)
    for f in range(4):
        ring = np.exp(-((r - (0.25 + 0.17 * f)) / 0.08) ** 2)
        img[0:cell, f * cell:(f + 1) * cell] = np.stack([ring * 120, ring * 255, ring * 160, ring * 255], -1)
        star = np.clip(1 - r / (0.35 + 0.6 * np.abs(np.cos(2 * (ang + f * np.pi / 8))) ** 8), 0, 1)
        img[cell:, f * cell:(f + 1) * cell] = np.stack([star * 255, star * 140, star * 255, star * 255], -1)
    return img


VMT = {
    "rf_spark": '"SpriteCard"\n{\n\t"$basetexture" "particle/rf_spark"\n\t"$additive" "1"\n\t"$overbrightfactor" "3"\n}\n',
    "rf_smoke": '"SpriteCard"\n{\n\t"$basetexture" "particle/rf_smoke"\n\t"$translucent" "1"\n\t"$overbrightfactor" "1.2"\n}\n',
    "rf_rope": '"SpriteCard"\n{\n\t"$basetexture" "particle/rf_rope"\n\t"$additive" "1"\n\t"$overbrightfactor" "2"\n}\n',
    "rf_sheet": '"SpriteCard"\n{\n\t"$basetexture" "particle/rf_sheet"\n\t"$translucent" "1"\n\t"$addself" "1.5"\n\t"$blendframes" "1"\n}\n',
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--encoding", type=int, default=2, choices=(2, 3, 4, 5))
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "particles"), exist_ok=True)
    os.makedirs(os.path.join(a.out, "maps"), exist_ok=True)
    os.makedirs(os.path.join(a.out, "materials", "particle"), exist_ok=True)
    w = lambda rel, data: open(os.path.join(a.out, rel), "wb").write(data)
    defs = definitions()
    root = root_of(defs)
    w("particles/rf_test.pcf", write_dmx(root, a.encoding))
    for v in (2, 3, 4, 5):
        w(f"particles/rf_test_v{v}.pcf", write_dmx(root, v))
    only = system("rf_map_only", "particle/rf_spark.vmt", [op("emit_instantaneously", num_to_emit=12)],
                  [op("Position Within Sphere Random", distance_max=8.0, speed_min=40.0, speed_max=80.0),
                   op("Lifetime Random", lifetime_min=0.8, lifetime_max=1.0)],
                  [op("Movement Basic", gravity=vec3(0, 0, -200)), op("Lifespan Decay")],
                  [op("render_animated_sprites")])
    w("particles/rf_test_map.pcf", write_dmx(root_of([only]), a.encoding))
    w("particles/particles_manifest.txt", b'"particles_manifest"\n{\n\t"file" "!particles/rf_test.pcf"\n}\n')
    w("maps/rf_test_chamber_particles.txt", b'"particles_manifest"\n{\n\t"file" "particles/rf_test_map.pcf"\n}\n')
    for name, text in VMT.items():
        w(f"materials/particle/{name}.vmt", text.encode())
    w("materials/particle/rf_spark.vtf", vtf_rgba(tex_spark()))
    w("materials/particle/rf_smoke.vtf", vtf_rgba(tex_smoke()))
    w("materials/particle/rf_rope.vtf", vtf_rgba(tex_rope(), clamp=False))
    q = lambda col, row: (col / 4, row / 2, (col + 1) / 4, (row + 1) / 2)
    sheet = sheet_resource([(False, [(1.0, q(c, 0)) for c in range(4)]), (False, [(1.0, q(c, 1)) for c in range(4)])])
    w("materials/particle/rf_sheet.vtf", vtf_rgba(tex_sheet(), sheet))
    print(f"particle test pack written to {a.out} ({len(defs) + 1} systems, encoding {a.encoding})")


if __name__ == "__main__":
    main()
