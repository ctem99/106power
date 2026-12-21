#!/usr/bin/env python3
"""Reads the text off a guest's screendump by the console's own font (stdlib and ImageMagick's magick).

usage: screentext.py <screendump>      prints "font: xnu" or "font: openbios", then the screen's lines

A cell is read only when its pixels equal a glyph exactly, so the text is what the screen shows and no guess; a cell
that equals none (the cursor, a picture) is printed as U+FFFD. The two fonts:
  xnu       the kernel's video console: iso_font, 8x16, white on black, a line every 16 pixels (osfmk/console/iso_font.c
            of tag xnu-1456.1.26, the same file as in xnu-1228.15.4); a line that fills the last column is joined
            with the next row, on which the kernel went on
  openbios  the fork's OpenBIOS: fontdata_8x8, a line every 10 pixels, the rows centred on the screen's height
            (roms/openbios/libopenbios/font_8x8.c in the main checkout's work/p16-qemu/)
The font with more cells read is taken. Exits 0 when at least 9 of 10 cells that are not blank were read; 1 when not
(no console text on the screen); 2 on a usage or read error.
"""
import collections, os, re, subprocess, sys

XNU = "/Volumes/osport/resources/os/src/macosx/xnu"


def run(*cmd):
    return subprocess.run(cmd, check=True, stdout=subprocess.PIPE).stdout


def glyphs(source, height, msb_left):
    """{pixel rows of a glyph: its character}, for the printable characters of a C font table."""
    text = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    text = text[text.index("{"):text.index("}")]
    data = [int(b, 16) for b in re.findall(r"0x([0-9a-fA-F]{2})\b", text)]
    if len(data) != 256 * height:
        raise ValueError("a font table of %d bytes, not %d" % (len(data), 256 * height))
    out = {}
    for c in range(0x20, 0x7F):
        rows = data[c * height:(c + 1) * height]
        out[tuple(r if msb_left else int("{:08b}".format(r)[::-1], 2) for r in rows)] = chr(c)
    return out


def read(ink, width, height, font, glyph_h, pitch, join):
    """(cells read, cells not blank, lines)"""
    cols, good, full, rows = width // 8, 0, 0, []
    for y in range((height % pitch) // 2, height - glyph_h + 1, pitch):
        row = ""
        for x in range(0, cols * 8, 8):
            cell = tuple(int(ink[(y + i) * width + x:(y + i) * width + x + 8], 2) for i in range(glyph_h))
            c = font.get(cell, "\ufffd")
            if any(cell):
                full += 1
                good += c != "\ufffd"
            row += c
        rows.append(row)
    lines, more = [], False
    for row in rows:
        if more:
            lines[-1] += row
        else:
            lines.append(row)
        more = join and row[-1] != " "
    lines = [l.rstrip() for l in lines]
    while lines and not lines[-1]:
        lines.pop()
    return good, full, lines


def main():
    if len(sys.argv) != 2:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 2
    git = run("git", "-C", os.path.dirname(os.path.abspath(__file__)), "rev-parse", "--path-format=absolute",
              "--git-common-dir").decode().strip()
    openbios = os.path.join(os.path.dirname(git), "work/p16-qemu", os.uname().machine,
                            "src/roms/openbios/libopenbios/font_8x8.c")
    ppm = run("magick", sys.argv[1], "-depth", "8", "ppm:-")
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", ppm)
    width, height, rgb = int(m.group(1)), int(m.group(2)), ppm[m.end():]
    px = [rgb[i:i + 3] for i in range(0, len(rgb), 3)]
    paper = collections.Counter(px).most_common(1)[0][0]
    ink = "".join("0" if p == paper else "1" for p in px)
    xnu = run("git", "-C", XNU, "show", "xnu-1456.1.26:osfmk/console/iso_font.c").decode("latin-1")
    with open(openbios, encoding="latin-1") as f:
        ob = f.read()
    best = max((read(ink, width, height, glyphs(xnu, 16, False), 16, 16, True) + ("xnu",),
                read(ink, width, height, glyphs(ob, 8, True), 8, 10, False) + ("openbios",)), key=lambda r: r[0])
    good, full, lines, name = best
    if not good or good * 10 < full * 9:
        sys.stderr.write("screentext: no console text: %d of %d cells read\n" % (good, full))
        return 1
    print("font: " + name)
    print("\n".join(lines))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, AttributeError, subprocess.CalledProcessError) as e:
        sys.stderr.write("screentext: %s\n" % e)
        sys.exit(2)
