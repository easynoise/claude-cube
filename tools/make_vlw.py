"""TTF -> TFT_eSPI Smooth Font (VLW) als C-Array.

Erzeugt eine Header-Datei mit einem PROGMEM-Array, das tft.loadFont(array) laden kann.
Benoetigt: pip install freetype-py

Aufruf:  python make_vlw.py <font.ttf> <pixelgroesse> <name> <ausgabe.h>
Beispiel: python make_vlw.py IBMPlexMono-Regular.ttf 14 PlexMono14 ../src/fonts/PlexMono14.h
"""
import struct
import sys

import freetype

CHARS = range(0x21, 0x7F)  # druckbares ASCII ohne Leerzeichen (macht TFT_eSPI selbst)


def load_glyphs(ttf, size):
    """Liefert (glyphs, ascent, descent); glyphs = [(cp, h, w, adv, dy, dx, bitmap)]."""
    face = freetype.Face(ttf)
    face.set_pixel_sizes(0, size)
    glyphs = []
    for cp in CHARS:
        face.load_char(chr(cp), freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_LIGHT)
        g = face.glyph
        bm = g.bitmap
        rows = bytearray()
        for r in range(bm.rows):
            start = r * bm.pitch
            rows += bytes(bm.buffer[start:start + bm.width])
        glyphs.append((cp, bm.rows, bm.width, g.advance.x >> 6, g.bitmap_top, g.bitmap_left, bytes(rows)))
    return glyphs, face.size.ascender >> 6, -(face.size.descender >> 6)


def build(ttf, size):
    glyphs, ascent, descent = load_glyphs(ttf, size)
    out = bytearray(struct.pack(">iiiiii", len(glyphs), 11, size, 0, ascent, descent))
    for cp, h, w, adv, dy, dx, _ in glyphs:
        out += struct.pack(">iiiiiii", cp, h, w, adv, dy, dx, 0)
    for *_, bmp in glyphs:
        out += bmp
    return out, glyphs[ord("0") - 0x21][3]


def main():
    ttf, size, name, dst = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    data, adv = build(ttf, size)
    with open(dst, "w", newline="\n") as f:
        f.write(f"// {name}: IBM Plex Mono, {size} px, ASCII, TFT_eSPI Smooth Font (VLW)\n")
        f.write("// Erzeugt mit tools/make_vlw.py. Schrift: SIL Open Font License 1.1 (siehe OFL.txt)\n")
        f.write("#pragma once\n#include <pgmspace.h>\n\n")
        f.write(f"// Zeichenbreite (Monospace): {adv} px\n")
        f.write(f"const uint8_t {name}[] PROGMEM = {{\n")
        for i in range(0, len(data), 24):
            f.write("  " + ",".join(f"0x{b:02x}" for b in data[i:i + 24]) + ",\n")
        f.write("};\n")
    print(f"{name}: {len(data)} Bytes, Zeichenbreite {adv} px")


if __name__ == "__main__":
    main()
