#!/usr/bin/env python3
"""Writes testdata/subtitles.mkv: six seconds of picture with three subtitle tracks.

0: PGS, 1: SRT, both kept with zlib as mkvmerge does it for PGS; 2: ASS with places.
The pictures are plain shapes of our own. Needs ffmpeg.

  scripts/make-subtitles-clip.py <out.mkv> [<out.sup>]
  scripts/make-subtitles-clip.py --dvd <out.mkv>     VobSub, for testdata/vobsub.mkv
"""
import re, struct, subprocess, sys, tempfile, zlib
from pathlib import Path


def segment(kind, ms, data):
    return b"PG" + struct.pack(">IIBH", ms * 90, 0, kind, len(data)) + data


def runs(rows):
    out = b""
    for row in rows:
        x = 0
        while x < len(row):
            n = 1
            while x + n < len(row) and row[x + n] == row[x] and n < 16000:
                n += 1
            color = row[x]
            if color and n < 3:
                out += bytes([color]) * n
            elif color:
                out += (bytes([0, 0x80 | n]) if n < 64 else struct.pack(">BH", 0, 0xC000 | n)) + bytes([color])
            else:
                out += bytes([0, n]) if n < 64 else struct.pack(">BH", 0, 0x4000 | n)
            x += n
        out += b"\0\0"
    return out


def shape(w, h, color):
    """A frame of colour 1 around a half transparent field, with a slope in it."""
    edge = lambda x, y: min(x, y, w - 1 - x, h - 1 - y) < 6
    return [[1 if edge(x, y) else color if x > y * 2 else 4 for x in range(w)] for y in range(h)]


def show(ms, number, parts, size=(1920, 1080)):
    places = b"".join(struct.pack(">HBBHH", i, 0, 0, x, y) for i, (x, y, _) in enumerate(parts))
    out = segment(0x16, ms, struct.pack(">HHBHBBBB", *size, 0x10, number, 0x80 if parts else 0, 0, 0, len(parts)) + places)
    if parts:
        colors = {1: (235, 128, 128, 255), 2: (81, 240, 90, 200), 3: (145, 34, 54, 255), 4: (16, 128, 128, 96)}
        out += segment(0x14, ms, b"\0\0" + b"".join(bytes([i, *c]) for i, c in colors.items()))
    for i, (_, _, rows) in enumerate(parts):
        data = struct.pack(">HH", len(rows[0]), len(rows)) + runs(rows)
        head = struct.pack(">HB", i, 0)
        half = len(data) // 2  # in two pieces
        out += segment(0x15, ms, head + b"\x80" + (len(data)).to_bytes(3, "big") + data[:half])
        out += segment(0x15, ms, head + b"\x40" + data[half:])
    return out + segment(0x80, ms, b"")


def number(data, at, keep):
    length = 9 - data[at].bit_length()
    value = int.from_bytes(data[at:at + length], "big")
    return (value if keep else value & ((1 << 7 * length) - 1)), at + length


def element(ident, body):
    return ident.to_bytes((ident.bit_length() + 7) // 8, "big") + (len(body) | 1 << 56).to_bytes(8, "big") + body


def children(data):
    at = 0
    while at < len(data):
        ident, at = number(data, at, True)
        size, at = number(data, at, False)
        yield ident, data[at:at + size]
        at += size


SEGMENT, CLUSTER, TRACKS, ENTRY, GROUP = 0x18538067, 0x1F43B675, 0x1654AE6B, 0xAE, 0xA0
BLOCK, SIMPLE, SEEK_HEAD, CUES, VOID, CRC = 0xA1, 0xA3, 0x114D9B74, 0x1C53BB6B, 0xEC, 0xBF


def compress(data, tracks):
    out = b""
    for ident, body in children(data):
        if ident in (SEEK_HEAD, CUES, VOID, CRC):
            continue
        if ident in (SEGMENT, CLUSTER, TRACKS, GROUP):
            body = compress(body, tracks)
        elif ident == ENTRY and dict(children(body))[0xD7][-1] in tracks:
            how = element(0x5034, element(0x4254, b"\0"))
            body += element(0x6D80, element(0x6240, element(0x5031, b"\0") + element(0x5032, b"\1") + element(0x5033, b"\0") + how))
        elif ident in (BLOCK, SIMPLE) and body[0] & 0x7F in tracks:
            body = body[:4] + zlib.compress(body[4:], 9)
        out += element(ident, body)
    return out


if sys.argv[1] == "--dvd":
    dvd = (720, 576)
    sup = show(0, 9, [], dvd) + show(1000, 0, [(100, 480, shape(501, 60, 2))], dvd) + show(3000, 1, [], dvd)
    sup += show(4000, 2, [(300, 40, shape(120, 41, 3))], dvd) + show(5000, 3, [], dvd)
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / "a.sup").write_bytes(sup)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "color=c=0x406080:s=720x576:r=25:d=6,setsar=64/45",
                        "-i", Path(folder) / "a.sup", "-map", "0", "-map", "1", "-c:v", "libx264", "-preset", "veryslow", "-g", "50",
                        "-pix_fmt", "yuv420p", "-c:s", "dvdsub", "-metadata:s:s:0", "language=ara", "-fflags", "+bitexact", Path(folder) / "b.mkv"], check=True)
        clip = (Path(folder) / "b.mkv").read_bytes()
    # ffmpeg leaves the end open (0xFFFF); in units of 1024/90000 s.
    for seconds in (2, 1):
        at = re.search(rb"\xff\xff..\x02\xff", clip, re.S).start()
        clip = clip[:at] + struct.pack(">H", seconds * 90000 // 1024 + 1) + clip[at + 2:]
    Path(sys.argv[2]).write_bytes(clip)
    sys.exit()

# ffmpeg counts from the first one.
sup = show(0, 9, []) + show(1000, 0, [(660, 900, shape(600, 100, 2)), (100, 60, shape(301, 80, 3))]) + show(3000, 1, [])
sup += show(4000, 2, [(700, 920, shape(520, 90, 3))]) + show(5000, 3, [])
srt = "1\n00:00:01,000 --> 00:00:02,000\n{\\an8}Above\n\n2\n00:00:01,500 --> 00:00:03,000\n" + "Below, and long enough to be worth it. " * 3 + "\n"
ass = """[Script Info]
PlayResX: 640
PlayResY: 360

[V4+ Styles]
Format: Name, Fontname, Fontsize, Alignment
Style: Default,Arial,20,2
Style: Sign,Arial,20,8

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,Speech
Dialogue: 0,0:00:01.00,0:00:03.00,Sign,,0,0,0,,A sign
Dialogue: 1,0:00:01.00,0:00:03.00,Sign,,0,0,0,,{\\bord3}A sign
Dialogue: 0,0:00:02.00,0:00:03.00,Default,,0,0,0,,{\\pos(320,40)}Placed
"""
with tempfile.TemporaryDirectory() as folder:
    tmp = Path(folder)
    (tmp / "a.sup").write_bytes(sup)
    (tmp / "b.srt").write_text(srt)
    (tmp / "c.ass").write_text(ass)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "color=c=0x406080:s=320x180:r=24:d=6",
                    "-i", tmp / "a.sup", "-i", tmp / "b.srt", "-i", tmp / "c.ass", "-map", "0", "-map", "1", "-map", "2", "-map", "3",
                    "-c:v", "libx264", "-preset", "veryslow", "-g", "48", "-pix_fmt", "yuv420p", "-c:s:0", "copy", "-c:s:1", "srt",
                    "-c:s:2", "ass", "-metadata:s:s:0", "language=ara", "-fflags", "+bitexact", tmp / "d.mkv"], check=True)
    Path(sys.argv[1]).write_bytes(compress((tmp / "d.mkv").read_bytes(), (2, 3)))
if len(sys.argv) > 2:
    Path(sys.argv[2]).write_bytes(sup)
