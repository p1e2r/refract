#!/usr/bin/env python3
"""Generate LZMA test vectors for tests/test_lzma.cpp. TEST TOOLING ONLY: uses Python's stdlib
lzma as an independent reference encoder; the product decoder (src/core/lzma.cpp) is clean-room.

usage: make_lzma_vectors.py OUTDIR [source.bsp]
"""
import lzma, os, random, struct, sys, zlib

out = sys.argv[1]
bsp_src = sys.argv[2] if len(sys.argv) > 2 else \
    "/home/claude/fixture/TestInstall/Portal 2/portal2/maps/rf_test_loose.bsp"
os.makedirs(out, exist_ok=True)
rng = random.Random(1234)

def enc(data, lc=3, lp=0, pb=2, dict_size=1 << 20):
    """-> (props5, raw_stream)"""
    f = [{"id": lzma.FILTER_LZMA1, "lc": lc, "lp": lp, "pb": pb, "dict_size": dict_size,
          "preset": 6}]
    blob = lzma.compress(data, format=lzma.FORMAT_ALONE, filters=f)
    return blob[:5], blob[13:]

def valve(data, **kw):
    props, stream = enc(data, **kw)
    return b"LZMA" + struct.pack("<II", len(data), len(stream)) + props + stream

def w(name, b):
    with open(os.path.join(out, name), "wb") as fh:
        fh.write(b)

text = (b"The quick brown fox jumps over the lazy dog. " * 40 +
        b"models/props/box.mdl\nmaterials/dev/dev_measuregeneric01.vmt\n" * 200)
vecs = {
    "empty": b"",
    "one": b"Z",
    "random": rng.randbytes(70000),
    "text": text,
    "rep": b"\x00" * 100000 + b"abc" * 30000 + b"\xff" * 5000,
    "mixed": b"".join(rng.randbytes(rng.randint(1, 300)) + b"hello" * rng.randint(0, 50) for _ in range(300)),
    "big": (rng.randbytes(1 << 20) + (b"0123456789" * 100000) + rng.randbytes(1 << 19)) * 3 +
           bytes(rng.choice(b"abcd") for _ in range(1 << 20)) * 1,  # ~5 MB
}
params = {"mixed": [(0, 0, 0), (4, 0, 4), (2, 2, 1), (0, 4, 0)], "text": [(3, 0, 2), (1, 1, 1)]}
for name, data in vecs.items():
    w(name + ".orig", data)
    for i, (lc, lp, pb) in enumerate([(3, 0, 2)] + params.get(name, [])):
        props, stream = enc(data, lc, lp, pb, 1 << (16 + i))
        tag = name if i == 0 else f"{name}.v{i}"
        w(tag + ".props", props); w(tag + ".stream", stream)
        if i: w(tag + ".orig", data)
    w(name + ".valve", valve(data))

# ---- BSP with LZMA'd lumps
b = open(bsp_src, "rb").read()
lumps = [struct.unpack_from("<iiii", b, 8 + i * 16) for i in range(64)]
compress = {1, 3, 7, 12, 13}
body = bytearray(); newdir = []
base = 1036
for i, (o, l, v, c) in enumerate(lumps):
    if l == 0:
        newdir.append((0, 0, v, c)); continue
    payload = b[o:o + l]
    fourcc = c
    if i in compress:
        payload = valve(payload); fourcc = l      # Valve stores the uncompressed size in fourCC
    while len(body) % 4: body.append(0)
    newdir.append((base + len(body), len(payload), v, fourcc))
    body += payload
hdr = bytearray(b[:1036])
for i, e in enumerate(newdir):
    struct.pack_into("<iiii", hdr, 8 + i * 16, *e)
w("lzma.bsp", bytes(hdr) + bytes(body))
w("orig.bsp", b)

# ---- BSP with LZMA'd game lump (sprp: 1 model name, 0 leafs, 0 props) + uncompressed copy
sprp = struct.pack("<i", 1) + b"models/props/box.mdl".ljust(128, b"\0") + struct.pack("<ii", 0, 0) + struct.pack("<i", 0)
def with_game_lump(entry_blobs_flags):
    # entries: [(data, flags)] placed after the game-lump directory; fileofs are absolute file offsets
    hdr = bytearray(b[:1036]); body = bytearray()
    glofs = 1036
    dirsize = 4 + 16 * len(entry_blobs_flags)
    pos = glofs + dirsize
    dirb = struct.pack("<i", len(entry_blobs_flags))
    datab = b""
    for (data, flags, ulen) in entry_blobs_flags:
        dirb += struct.pack("<iHHii", 0x73707270, flags, 4, pos + len(datab), ulen)
        datab += data
    full = dirb + datab
    for i in range(64): struct.pack_into("<iiii", hdr, 8 + i * 16, 0, 0, 0, 0)
    struct.pack_into("<iiii", hdr, 8 + 35 * 16, glofs, len(full), 0, 0)
    return bytes(hdr) + full
w("game_plain.bsp", with_game_lump([(sprp, 0, len(sprp))]))
w("game_lzma.bsp", with_game_lump([(valve(sprp), 1, len(sprp))]))

# ---- zip with stored, deflate and LZMA (method 14) entries
def zip_build(entries):
    out = bytearray(); cd = bytearray()
    for name, data, method in entries:
        crc = zlib.crc32(data) & 0xFFFFFFFF
        if method == 0: comp = data
        elif method == 8:
            c = zlib.compressobj(9, zlib.DEFLATED, -15); comp = c.compress(data) + c.flush()
        elif method == 14:
            props, stream = enc(data)
            comp = bytes([9, 20]) + struct.pack("<H", 5) + props + stream
        nm = name.encode()
        extra = b"\x01\x02\x03\x04" if method == 14 else b""
        lho = len(out)
        out += struct.pack("<IHHHHHIIIHH", 0x04034b50, 63 if method == 14 else 20, 0, method, 0, 0x21,
                           crc, len(comp), len(data), len(nm), len(extra)) + nm + extra + comp
        cd += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014b50, 63, 63 if method == 14 else 20, 0, method, 0, 0x21,
                          crc, len(comp), len(data), len(nm), 0, 0, 0, 0, 0, lho) + nm
    cdo = len(out)
    out += cd + struct.pack("<IHHHHIIH", 0x06054b50, 0, 0, len(entries), len(entries), len(cd), cdo, 0)
    return bytes(out)
ents = [("materials/a.vmt", text, 14), ("materials/b.vmt", b"stored!", 0),
        ("scripts/c.txt", text * 2, 8), ("models/rand.bin", vecs["random"], 14), ("empty.txt", b"", 14)]
w("pak.zip", zip_build(ents))
for n, d, _ in ents: w("pak." + n.replace("/", "_"), d)
print("ok", out)
