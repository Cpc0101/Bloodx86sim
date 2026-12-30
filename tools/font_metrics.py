"""Compile DejaVu glyph metrics and coverage for freestanding ARM64 text."""
from pathlib import Path
import sys

try:
    from PIL import ImageFont
except ImportError:
    sys.exit("Building the UI sample needs Pillow (Debian python3-pil) and fonts-dejavu-core")


def generate(root, output):
    masks = bytearray()
    with output.open("w", encoding="ascii") as out:
        out.write("/* DejaVu Sans glyph data, see guest/DejaVu-LICENSE */\n")
        out.write("static const struct face faces[2][6] = {\n")
        for suffix in ("", "-Bold"):
            path = root / f"DejaVuSans{suffix}.ttf"
            out.write("{\n")
            sizes = (14, 15, 16, 18, 25, 54) if suffix else (14, 16, 18, 25, 40, 82)
            for size in sizes:
                font = ImageFont.truetype(str(path), size)
                ascent, descent = font.getmetrics()
                out.write(f"{{{size},{ascent},{descent},{{\n")
                for code in range(32, 127):
                    char = chr(code)
                    bitmap, (x, y) = font.getmask2(char, mode="L", anchor="ls")
                    width, height = bitmap.size
                    advance = round(font.getlength(char) * 64)
                    out.write(f"{{{len(masks)},{advance},{x},{y},{width},{height}}},\n")
                    masks += bytes(bitmap)
                out.write("}},\n")
            out.write("},\n")
        out.write("};\nstatic const unsigned char coverage[] = {\n")
        for i in range(0, len(masks), 32):
            out.write(",".join(map(str, masks[i:i+32])) + ",\n")
        out.write("};\n")


if __name__ == "__main__":
    destination = Path(sys.argv[2])
    temp = destination.with_suffix(".tmp")
    generate(Path(sys.argv[1]), temp)
    temp.replace(destination)
