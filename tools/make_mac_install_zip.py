#!/usr/bin/env python3
"""Generate SYNTHETIC macOS-layout Portal 2 install trees and zips for testing Refract's importer.

Nothing here is real game data: every file is dummy text or random bytes from a seeded PRNG.

Outputs (under --out):
  tree/Portal 2/...          the full synthetic install (portal2.app, bin/*.dylib, game dirs, junk)
  expected/...               what the importer must extract (game files only, canonical top dirs)
  standard.zip               ordinary zip written by Python's zipfile
  ditto.zip                  "ditto/Archive Utility style": data descriptors (bit 3, with signature),
                             no zip64, local sizes 0, and central-directory local-header offsets
                             wrapped modulo --wrap (default 32 MiB) to mimic a >4 GB Finder zip
  ditto_nosig.zip            same, data descriptors without the PK\\7\\8 signature (deflate only)
  ditto_sig64.zip            same, data descriptors with 64-bit size fields
  ditto_nocd.zip             ditto layout with the central directory/EOCD cut off entirely
  slip.zip                   contains ../ and absolute entry names (must be skipped)
  windows.zip                backslash separators, PORTAL2 upper-case, nested prefix, no junk
  ditto_badcrc.zip           ditto.zip with a wrong CRC in one descriptor (portal2/pak01_000.vpk)
  ditto_baddata.zip          ditto.zip with one flipped data byte in a stored file
  standard_baddata.zip       standard.zip with one flipped data byte in a stored file

Test hook counterpart: the importer honours env REFRACT_ZIP_OFFSET_WRAP=<N> by treating central
directory offsets modulo N, which is exactly what --wrap N writes into the ditto-style zips.

Usage: make_mac_install_zip.py --out DIR [--wrap 33554432] [--big-mb 70] [--seed 1]
License: MIT
"""
import argparse, json, os, random, shutil, struct, sys, unicodedata, zipfile, zlib

PFX = "Portal 2/"
CORRUPT_TARGET = "Portal 2/portal2/pak01_000.vpk"   # stored in all zips


def rbytes(rng, n):
    return rng.randbytes(n)


def semi_compressible(rng, n):
    """Random 4 KiB blocks, about half of which repeat an earlier block (so deflate has work to do)."""
    blocks, out, total = [], [], 0
    while total < n:
        if blocks and rng.random() < 0.5:
            b = rng.choice(blocks)
        else:
            b = rng.randbytes(4096)
            blocks.append(b)
            if len(blocks) > 4:         # repeats stay inside deflate's 32 KiB window
                blocks.pop(0)
        out.append(b)
        total += len(b)
    return b"".join(out)[:n]


def build_tree(root, rng, big_mb):
    """Create the synthetic install. Returns list of (relpath_from_PFX, kind) where kind in
    'game' (must be imported), 'skip'. Paths use '/' and original (possibly NFD) spelling."""
    files = []   # (rel, bytes, kind)

    def add(rel, data, kind):
        files.append((rel, data, kind))

    text = lambda s: s.encode()
    # --- macOS bundle + binaries (all skipped)
    add("portal2.app/Contents/MacOS/portal2_osx", b"\xcf\xfa\xed\xfe" + rbytes(rng, 2048), "skip")
    add("portal2.app/Contents/Info.plist", text("<plist>dummy</plist>\n"), "skip")
    add("portal2.app/Contents/Resources/portal2/gameinfo.txt", text('"GameInfo" { decoy }\n'), "skip")
    add("portal2_osx", b"\xcf\xfa\xed\xfe" + rbytes(rng, 1024), "skip")
    add("hl2_osx", b"\xcf\xfa\xed\xfe" + rbytes(rng, 1024), "skip")
    add("steam_appid.txt", text("620\n"), "skip")
    add(".DS_Store", rbytes(rng, 64), "skip")
    add("Icon\r", b"", "skip")
    add("bin/launcher.dylib", rbytes(rng, 4096), "skip")
    add("bin/vguimatsurface.dylib", rbytes(rng, 4096), "skip")
    add("bin/osx32/filesystem_stdio.dylib", rbytes(rng, 4096), "skip")
    # --- game data
    add("portal2/gameinfo.txt", text('"GameInfo"\n{\n\tgame "Synthetic Test"\n\ttitle "not portal 2"\n}\n') * 20, "game")
    add("portal2/pak01_dir.vpk", rbytes(rng, 777), "game")
    add("portal2/pak01_000.vpk", rbytes(rng, 150_000), "game")
    add("portal2/cfg/config.cfg", text("// synthetic\nbind w +forward\n") * 50, "game")
    add("portal2/maps/sp_test.bsp", semi_compressible(rng, 300_000), "game")
    add("portal2/resource/" + unicodedata.normalize("NFD", "café_résumé.txt"), text("nfd file\n"), "game")
    add("portal2/materials/" + unicodedata.normalize("NFD", "Éclair") + "/x.vmt", text('"LightmappedGeneric" {}\n'), "game")
    add("portal2/empty.txt", b"", "game")
    add("portal2/bin/server.dylib", rbytes(rng, 2048), "skip")
    add("portal2/bin/osx32/client.dylib", rbytes(rng, 2048), "skip")
    add("portal2/bin/linux32/server.so", rbytes(rng, 2048), "skip")
    add("portal2/scripts/helper.so", rbytes(rng, 512), "skip")
    add("portal2/scripts/tool.exe", rbytes(rng, 512), "skip")
    add("portal2/scripts/lib.dll", rbytes(rng, 512), "skip")
    add("portal2/.DS_Store", rbytes(rng, 64), "skip")
    add("portal2/._gameinfo.txt", rbytes(rng, 120), "skip")
    add("portal2/Icon\r", b"", "skip")
    add("portal2_dlc1/pak01_dir.vpk", rbytes(rng, 5000), "game")
    add("portal2_dlc1/dlc1_big.vpk", semi_compressible(rng, big_mb * 1024 * 1024), "game")
    add("portal2_dlc1/maps/dlc1.bsp", rbytes(rng, 40_000), "game")
    add("portal2_dlc2/gameinfo.txt", text('"GameInfo" { dlc2 }\n'), "game")
    add("portal2_dlc2/pak01_dir.vpk", rbytes(rng, 2222), "game")
    add("update/version.txt", text("ver 1\n"), "game")
    add("platform/platform_misc_dir.vpk", rbytes(rng, 3000), "game")
    add("platform/.DS_Store", rbytes(rng, 64), "skip")
    for rel, data, _ in files:
        p = os.path.join(root, "tree", PFX + rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
    return files


def write_expected(root, files):
    for rel, data, kind in files:
        if kind != "game":
            continue
        parts = rel.split("/")
        p = os.path.join(root, "expected", *parts)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)


STORED = {"portal2/pak01_dir.vpk", "portal2/pak01_000.vpk", "portal2_dlc1/pak01_dir.vpk", "platform/platform_misc_dir.vpk"}


def entry_list(files, with_junk=True, prefix=PFX, upper=False, sep="/"):
    """Archive entry records: (name, data|None(dir), method). Directories first (pre-order)."""
    ents, seen = [], set()

    def mkname(rel):
        n = prefix + rel
        if upper:
            first, _, rest = rel.partition("/")
            if first in ("portal2", "portal2_dlc1", "portal2_dlc2", "update", "platform"):
                n = prefix + first.upper() + ("/" + rest if rest else "")
        return n.replace("/", sep)

    def add_dirs(rel):
        parts = rel.split("/")[:-1]
        cur = ""
        for d in parts:
            cur = cur + d + "/"
            n = mkname(cur.rstrip("/")) + sep
            if n not in seen:
                seen.add(n)
                ents.append((n, None, 0))

    # prefix dirs
    acc = ""
    for d in prefix.rstrip("/").split("/"):
        acc += d + "/"
        n = acc.replace("/", sep)
        if n not in seen:
            seen.add(n)
            ents.append((n, None, 0))
    for rel, data, kind in files:
        if kind == "skip" and not with_junk and (rel.endswith(".DS_Store") or "/._" in "/" + rel or rel.endswith("Icon\r")):
            continue
        add_dirs(rel)
        method = 0 if rel in STORED else 8
        ents.append((mkname(rel), data, method))
    if with_junk:
        for rel in ("portal2/._gameinfo.txt", "portal2_dlc1/._pak01_dir.vpk"):
            n = "__MACOSX/" + PFX + os.path.dirname(rel) + "/._" + os.path.basename(rel)
            ents.append((n, b"\x00\x05\x16\x07" + b"\x00" * 100, 8))
    return ents


def deflate_raw(data, level=6):
    c = zlib.compressobj(level, zlib.DEFLATED, -15)
    return c.compress(data) + c.flush()


DOS_TIME, DOS_DATE = (12 << 11) | (30 << 5), ((2025 - 1980) << 9) | (6 << 5) | 15


def write_ditto(path, ents, wrap, desc="sig", cd=True, bad_crc=None, bad_data=None):
    """Mimic Archive Utility: bit-3 data descriptors, no zip64, offsets wrapped in the central directory."""
    records = []
    with open(path, "wb") as f:
        for name, data, method in ents:
            off = f.tell()
            nb = name.encode("utf-8")
            is_dir = data is None
            if desc == "nosig" and method == 0 and not is_dir:
                method = 8     # unsigned descriptors cannot delimit stored data
            flags = 0 if is_dir else 8
            extra = struct.pack("<HHBI", 0x5455, 5, 1, 1750000000)
            f.write(struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, method, DOS_TIME, DOS_DATE, 0, 0, 0, len(nb), len(extra)))
            f.write(nb)
            f.write(extra)
            if is_dir:
                records.append((nb, 0, 0, 0, 0, flags, off, True))
                continue
            crc = zlib.crc32(data) & 0xFFFFFFFF
            comp = data if method == 0 else deflate_raw(data, 1 if len(data) > 1 << 20 else 6)
            dstart = f.tell()
            if bad_data == name:
                b = bytearray(comp)
                b[len(b) // 2] ^= 0x40
                comp = bytes(b)
            f.write(comp)
            dcrc = crc ^ 1 if bad_crc == name else crc
            if desc == "sig":
                f.write(struct.pack("<IIII", 0x08074B50, dcrc, len(comp) & 0xFFFFFFFF, len(data) & 0xFFFFFFFF))
            elif desc == "nosig":
                f.write(struct.pack("<III", dcrc, len(comp) & 0xFFFFFFFF, len(data) & 0xFFFFFFFF))
            elif desc == "sig64":
                f.write(struct.pack("<IIQQ", 0x08074B50, dcrc, len(comp), len(data)))
            else:
                raise ValueError(desc)
            records.append((nb, crc, len(comp), len(data), method, flags, off, False))
        if not cd:
            return
        cd_start = f.tell()
        for nb, crc, csz, usz, method, flags, off, is_dir in records:
            extra = struct.pack("<HHBI", 0x5455, 5, 1, 1750000000)
            ext_attr = (0o40755 << 16) | 0x10 if is_dir else (0o100644 << 16)
            f.write(struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 0x031E, 20, flags, method, DOS_TIME, DOS_DATE,
                                crc, csz & 0xFFFFFFFF, usz & 0xFFFFFFFF, len(nb), len(extra), 0, 0, 0, ext_attr,
                                (off % wrap) if wrap else off))
            f.write(nb)
            f.write(extra)
        cd_end = f.tell()
        f.write(struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(records) & 0xFFFF, len(records) & 0xFFFF,
                            (cd_end - cd_start) & 0xFFFFFFFF, cd_start & 0xFFFFFFFF, 0))


def write_standard(path, ents, bad_data=None):
    with zipfile.ZipFile(path, "w") as z:
        for name, data, method in ents:
            zi = zipfile.ZipInfo(name, date_time=(2025, 6, 15, 12, 30, 0))
            if data is None:
                zi.external_attr = (0o40755 << 16) | 0x10
                z.writestr(zi, b"")
                continue
            zi.external_attr = 0o100644 << 16
            zi.compress_type = zipfile.ZIP_STORED if method == 0 else zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
    if bad_data:
        with zipfile.ZipFile(path) as z:
            zi = z.getinfo(bad_data)
            ofs = zi.header_offset + 30 + len(zi.filename.encode("utf-8")) + len(zi.extra) + zi.file_size // 2
        with open(path, "r+b") as f:
            f.seek(ofs)
            b = f.read(1)
            f.seek(ofs)
            f.write(bytes([b[0] ^ 0x40]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True)
    ap.add_argument("--wrap", type=int, default=32 * 1024 * 1024, help="wrap central-directory offsets modulo this")
    ap.add_argument("--big-mb", type=int, default=70)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    if os.path.exists(a.out):
        shutil.rmtree(a.out)
    os.makedirs(a.out)
    rng = random.Random(a.seed)
    files = build_tree(a.out, rng, a.big_mb)
    write_expected(a.out, files)
    ents = entry_list(files)
    out = lambda n: os.path.join(a.out, n)
    write_standard(out("standard.zip"), ents)
    write_standard(out("standard_baddata.zip"), ents, bad_data=CORRUPT_TARGET)
    write_ditto(out("ditto.zip"), ents, a.wrap, "sig")
    write_ditto(out("ditto_nosig.zip"), ents, a.wrap, "nosig")
    write_ditto(out("ditto_sig64.zip"), ents, a.wrap, "sig64")
    write_ditto(out("ditto_nocd.zip"), ents, a.wrap, "sig", cd=False)
    write_ditto(out("ditto_badcrc.zip"), ents, a.wrap, "sig", bad_crc=CORRUPT_TARGET)
    write_ditto(out("ditto_baddata.zip"), ents, a.wrap, "sig", bad_data=CORRUPT_TARGET)
    # zip-slip attempt: unsafe names must be skipped
    with zipfile.ZipFile(out("slip.zip"), "w") as z:
        z.writestr("Portal 2/portal2/gameinfo.txt", "ok\n")
        z.writestr("Portal 2/portal2/../../evil.txt", "evil\n")
        z.writestr("Portal 2/portal2/..\\..\\evil2.txt", "evil\n")
        z.writestr("/abs_evil.txt", "evil\n")
        z.writestr("Portal 2/portal2/maps/ok.bsp", "fine\n")
    # Windows-style: backslashes, upper-case game dirs, deeper prefix, no mac junk
    wfiles = [(r, d, k) for r, d, k in files if k == "game"]
    went = entry_list(wfiles, with_junk=False, prefix="Steam/steamapps/common/Portal 2/", upper=True, sep="\\")
    write_standard(out("windows.zip"), [(n, d, m) for n, d, m in went])
    json.dump({"wrap": a.wrap, "corrupt_target": CORRUPT_TARGET,
               "zips": sorted(n for n in os.listdir(a.out) if n.endswith(".zip"))}, sys.stdout)
    print()


if __name__ == "__main__":
    main()
