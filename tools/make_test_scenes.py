#!/usr/bin/env python3
"""Refract synthetic scenes + closed-caption generator (MIT).

Writes ORIGINAL placeholder data only (invented names and text, no Valve content):
  OUTDIR/scenes/scenes.image            VSIF v2|v3, LZMA-wrapped "bvcd" scenes
  OUTDIR/scenes/rftest/loose.vcd        a loose text .vcd
  OUTDIR/resource/closecaption_english.dat   compiled VCCD captions (UCS-2 blocks)
  OUTDIR/resource/closecaption_english.txt   UTF-16LE KeyValues source (tokens the .dat lacks)
  OUTDIR/scripts/game_sounds_rftest.txt   soundscript entries RFTest.Line1/2 (CHAN_VOICE)
  OUTDIR/sound/rftest/line1.wav, line2.wav   short sine "voice" clips (2 s / 1.5 s)
LZMA uses Python's stdlib (tests only), re-wrapped in Valve's header: "LZMA" u32 actual u32 lzmaSize props[5].

Usage: make_test_scenes.py OUTDIR [--version 2|3]
"""
import lzma
import math
import os
import struct
import sys
import zlib

T = {"unspecified": 0, "section": 1, "expression": 2, "lookat": 3, "moveto": 4, "speak": 5, "gesture": 6,
     "sequence": 7, "face": 8, "firetrigger": 9, "flexanimation": 10, "subscene": 11, "loop": 12, "interrupt": 13,
     "stoppoint": 14, "permitresponses": 15, "generic": 16, "camera": 17, "script": 18}


class Pool:
    def __init__(self):
        self.s = []

    def idx(self, x):
        if x is None or x == "":
            return -1
        if x not in self.s:
            self.s.append(x)
        return self.s.index(x)


def ev(type, start, end=-1.0, name="", p1="", p2="", p3="", flags=0x08, loop=-1, cc_token="", cc_type=0):
    return dict(type=type, start=start, end=end, name=name, p=[p1, p2, p3], flags=flags, loop=loop,
                cc_token=cc_token, cc_type=cc_type)


def pack_event(pool, e):
    b = struct.pack("<Bhff", T[e["type"]], pool.idx(e["name"]), e["start"], e["end"])
    b += struct.pack("<hhh", *[pool.idx(x) for x in e["p"]])
    b += b"\x00"                                   # ramp count
    b += struct.pack("<Bf", e["flags"], 0.0)       # flags, distance to target
    b += b"\x00\x00"                               # relative tags, timing tags
    b += b"\x00\x00"                               # absolute tags (playback, original)
    if e["type"] == "gesture":
        b += struct.pack("<f", 0.0)
    b += b"\x00"                                   # uses-tag flag
    b += b"\x00"                                   # flex tracks
    if e["type"] == "loop":
        b += struct.pack("<b", e["loop"])
    if e["type"] == "speak":
        b += struct.pack("<BhB", e["cc_type"], pool.idx(e["cc_token"]), 0)
    return b


def pack_scene(pool, scene_events, actors):
    b = b"bvcd" + struct.pack("<Bi", 4, 0x1234)
    b += struct.pack("<B", len(scene_events))
    for e in scene_events:
        b += pack_event(pool, e)
    b += struct.pack("<B", len(actors))
    for name, channels in actors:
        b += struct.pack("<hB", pool.idx(name), len(channels))
        for cname, evs in channels:
            b += struct.pack("<hB", pool.idx(cname), len(evs))
            for e in evs:
                b += pack_event(pool, e)
            b += b"\x01"                           # channel active
        b += b"\x01"                               # actor active
    b += b"\x00"                                   # scene ramp
    b += b"\x00"                                   # ignore phonemes
    return b


def valve_lzma(raw):
    c = lzma.compress(raw, format=lzma.FORMAT_ALONE,
                      filters=[{"id": lzma.FILTER_LZMA1, "dict_size": 1 << 16, "lc": 3, "lp": 0, "pb": 2}])
    props, stream = c[:5], c[13:]                  # drop 5 props + 8-byte size
    return b"LZMA" + struct.pack("<II", len(raw), len(stream)) + props + stream


def scenes():
    """name -> (scene-level events, actors). Original invented content."""
    s = {}
    s["scenes/rftest/intro.vcd"] = ([], [
        ("narrator", [("audio", [
            ev("speak", 0.2, 2.2, "RFTest.Line1", "RFTest.Line1"),
            ev("speak", 2.6, 4.1, "RFTest.Line2", "RFTest.Line2")])]),
        ("lamp", [("triggers", [
            ev("firetrigger", 1.0, -1.0, "", "1"),
            ev("firetrigger", 3.0, -1.0, "", "3")]),
            ("gestures", [ev("gesture", 0.5, 1.5, "wave", "wave")])])])
    s["scenes/rftest/looper.vcd"] = ([ev("loop", 1.0, -1.0, "", "0.0", loop=2)],
                                     [("narrator", [("audio", [ev("speak", 0.0, 0.5, "RFTest.Line1", "RFTest.Line1")])])])
    s["scenes/rftest/short.vcd"] = ([], [
        ("narrator", [("audio", [ev("speak", 0.0, 1.5, "RFTest.Line2", "RFTest.Line2")])])])
    return s


def make_image(version):
    pool = Pool()
    blobs = []
    for path, (sev, actors) in scenes().items():
        raw = pack_scene(pool, sev, actors)
        sounds = sorted({e["p"][0] for _, chs in actors for _, evs in chs for e in evs if e["type"] == "speak"})
        for snd in sounds:
            pool.idx(snd)
        blobs.append((path, valve_lzma(raw), sounds))
    # layout: header, string offsets, strings, summaries, data, entries
    nstr = len(pool.s)
    off = 20 + 4 * nstr
    stroffs = []
    strdata = b""
    for x in pool.s:
        stroffs.append(off + len(strdata))
        strdata += x.encode() + b"\0"
    off += len(strdata)
    summ = b""
    summ_offs = []
    for path, _, sounds in blobs:
        summ_offs.append(off + len(summ))
        summ += struct.pack("<I", 4100)
        if version >= 3:
            summ += struct.pack("<I", 0)
        summ += struct.pack("<i", len(sounds)) + b"".join(struct.pack("<i", pool.idx(x)) for x in sounds)
    off += len(summ)
    data = b""
    data_offs = []
    for _, blob, _ in blobs:
        data_offs.append(off + len(data))
        data += blob
    off += len(data)
    entries = b""
    for i, (path, blob, _) in enumerate(blobs):
        crc = zlib.crc32(path.lower().replace("/", "\\").encode()) & 0xFFFFFFFF
        entries += struct.pack("<IiII", crc, data_offs[i], len(blob), summ_offs[i])
    entries = entries.replace(b"", b"")
    out = b"VSIF" + struct.pack("<iiii", version, len(blobs), nstr, off)
    out += b"".join(struct.pack("<i", o) for o in stroffs) + strdata + summ + data + entries
    return out


CAPTIONS = {
    "RFTest.Line1": "<clr:120,200,255>Placeholder line one, spoken by the narrator.",
    "RFTest.Line2": "<b>Placeholder line two</b> wraps onto more text so the box has to wrap this very long invented sentence across several lines <i>and</i> keep going a little further.",
    "RFTest.Beep": "<sfx><norepeat:5>[invented machine beep]",
    "RFTest.Cr": "First half<cr>Second half after a break",
}
TXT_ONLY = {"RFTest.OnlyInTxt": "Text-file only placeholder.", "RFTest.Delayed": "<delay:1>Shown one second late."}


def make_dat():
    block_size = 8192
    items = []
    block, offset = 0, 0
    data = [bytearray(block_size)]
    for tok, text in CAPTIONS.items():
        enc = text.encode("utf-16-le") + b"\0\0"
        if offset + len(enc) > block_size:
            block += 1
            offset = 0
            data.append(bytearray(block_size))
        data[block][offset:offset + len(enc)] = enc
        items.append((zlib.crc32(tok.lower().encode()) & 0xFFFFFFFF, block, offset, len(enc)))
        offset += len(enc)
    items.sort()
    dir_bytes = b"".join(struct.pack("<IiHH", *i) for i in items)
    data_offset = 24 + len(dir_bytes)
    data_offset = (data_offset + 511) & ~511
    hdr = b"VCCD" + struct.pack("<iiiii", 1, len(data), block_size, len(items), data_offset)
    body = hdr + dir_bytes
    body += b"\0" * (data_offset - len(body))
    return body + b"".join(bytes(d) for d in data)


def make_txt():
    lines = ['"lang"', "{", '\t"Language" "English"', '\t"Tokens"', "\t{"]
    for k, v in {**CAPTIONS, **TXT_ONLY}.items():
        lines.append('\t\t"%s" "%s"' % (k, v))
    lines += ["\t}", "}"]
    return b"\xff\xfe" + "\r\n".join(lines).encode("utf-16-le")


def wav(freq, secs, rate=22050):
    n = int(rate * secs)
    pcm = b"".join(struct.pack("<h", int(6000 * math.sin(2 * math.pi * freq * i / rate))) for i in range(n))
    return b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16) \
        + b"data" + struct.pack("<I", len(pcm)) + pcm


SOUNDSCRIPT = '''"RFTest.Line1"
{
\t"channel" "CHAN_VOICE"
\t"volume" "1"
\t"soundlevel" "SNDLVL_NORM"
\t"wave" "rftest/line1.wav"
}
"RFTest.Line2"
{
\t"channel" "CHAN_VOICE"
\t"volume" "1"
\t"soundlevel" "SNDLVL_NORM"
\t"wave" "rftest/line2.wav"
}
'''

LOOSE_VCD = '''// Choreo version 1
actor "narrator"
{
\tchannel "audio"
\t{
\t\tevent speak "Line"
\t\t{
\t\t\ttime 0.1 1.6
\t\t\tparam "RFTest.Line2"
\t\t}
\t}
}
actor "lamp"
{
\tchannel "t"
\t{
\t\tevent firetrigger "T"
\t\t{
\t\t\ttime 0.5 -1
\t\t\tparam "2"
\t\t}
\t}
}
scalesettings
{
\t"CChoreoView" "100"
}
'''


def main(out, version=2):
    for d in ("scenes/rftest", "resource", "sound/rftest", "scripts"):
        os.makedirs(os.path.join(out, d), exist_ok=True)
    w = lambda p, b: open(os.path.join(out, p), "wb").write(b)
    w("scenes/scenes.image", make_image(version))
    w("scenes/rftest/loose.vcd", LOOSE_VCD.encode())
    w("resource/closecaption_english.dat", make_dat())
    w("resource/closecaption_english.txt", make_txt())
    w("scripts/game_sounds_rftest.txt", SOUNDSCRIPT.encode())
    w("sound/rftest/line1.wav", wav(440, 2.0))
    w("sound/rftest/line2.wav", wav(330, 1.5))
    print("wrote synthetic scenes (VSIF v%d) to %s" % (version, out))


if __name__ == "__main__":
    a = sys.argv[1:]
    if not a:
        sys.exit(__doc__)
    ver = int(a[a.index("--version") + 1]) if "--version" in a else 2
    main(a[0], ver)
