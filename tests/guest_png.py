"""PNG fixtures with exact premultiplied BGRA, round trips and malformed input."""
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zlib

from guest_ui import CLI, OUT, ROOT, png_bytes

SIGNATURE = b"\x89PNG\r\n\x1a\n"
ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
         (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def chunk(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name+data))


def header(w, h, depth, kind, adam):
    return chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, kind, 0, 0, adam))


def row_bytes(samples, depth):
    if depth == 8:
        return bytes(samples)
    if depth == 16:
        return struct.pack(">" + "H" * len(samples), *samples)
    bits = "".join(f"{v:0{depth}b}" for v in samples)
    return bytes(int(bits[i:i+8].ljust(8, "0"), 2) for i in range(0, len(bits), 8))


def filter_row(data, previous, step, mode):
    encoded = bytearray([mode])
    for i, v in enumerate(data):
        a = data[i-step] if i >= step else 0
        b = previous[i] if previous else 0
        c = previous[i-step] if previous and i >= step else 0
        prediction = min((a, b, c), key=lambda x: abs(a+b-c-x))
        encoded.append((v - [0, a, b, (a+b)//2, prediction][mode]) % 256)
    return encoded


def fixture(kind, d, adam=False, w=17, h=9):
    m = (1 << d) - 1
    palette = [(i*13 % 256, i*29 % 256, (255-11*i) % 256, i*55 % 256) for i in range(m+1)] if kind == 3 else []
    result = SIGNATURE + header(w, h, d, kind, adam)
    if kind == 3:
        result += chunk(b"PLTE", bytes(v for rgb in palette for v in rgb[:3]))
        result += chunk(b"tRNS", bytes(p[3] for p in palette))
    if kind in (0, 2):
        result += chunk(b"tRNS", bytes(2 if kind == 0 else 6))
    raw, expected = bytearray(), bytearray(4*w*h)
    for sx, sy, dx, dy in ADAM7 if adam else [(0, 0, 1, 1)]:
        if sx >= w or sy >= h:
            continue
        previous = b""
        for y in range(sy, h, dy):
            values = []
            for x in range(sx, w, dx):
                n = x+3*y
                r, g, b, a = [(n*v) % (m+1) for v in (877, 141, 59, 111)]
                pixel = {0: [r], 2: [r, g, b], 3: [r], 4: [r, a], 6: [r, g, b, a]}[kind]
                values.extend(pixel)
                if kind == 3:
                    r, g, b, a = palette[r]
                else:
                    if kind in (0, 4):
                        g = b = r
                    if kind in (0, 2):
                        a = m if any(pixel) else 0
                    r, g, b, a = (round(v*255/m) for v in (r, g, b, a))
                pos = 4*(y*w+x)
                expected[pos:pos+4] = bytes([(v*a+127)//255 for v in (b, g, r)] + [a])
            row = row_bytes(values, d)
            step = (len(pixel)*d+7)//8
            raw.extend(filter_row(row, previous, step, (y+sx)%5))
            previous = row
    compressed = zlib.compress(raw)
    result += chunk(b"IDAT", compressed[:3]) + chunk(b"IDAT", compressed[3:])
    return result + chunk(b"IEND", b""), expected


def malformed():
    head = SIGNATURE + header(1, 1, 8, 6, False)
    data = chunk(b"IDAT", zlib.compress(bytes(5)))
    end = chunk(b"IEND", b"")
    yield head + data
    yield head + data + end + b"junk"
    yield head + data + end[:-1] + b"!"
    yield head + data[:-1] + bytes([data[-1] ^ 1]) + end
    yield head + chunk(b"ILGL", b"critical") + data + end
    yield head + chunk(b"IDAT", zlib.compress(b"\x05" + bytes(4))) + end
    yield head + chunk(b"IDAT", zlib.compress(bytes(512))) + end
    yield head + chunk(b"IDAT", zlib.compress(bytes(4))) + end
    yield head + data + chunk(b"tEXt", b"key\0value") + data + end
    yield SIGNATURE + header(17000, 17000, 8, 6, False) + data + end
    yield SIGNATURE + header(1, 1, 1, 6, False) + data + end
    pal = SIGNATURE + header(1, 1, 8, 3, False)
    invalid = chunk(b"IDAT", zlib.compress(b"\x00\x01"))
    yield pal + invalid + end
    yield pal + chunk(b"PLTE", bytes(3)) + invalid + end
    yield head + b"\xff\xff\xff\xff" + data + end


class Images(unittest.TestCase):
    def test_images(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            resources = root / "images"
            resources.mkdir()
            expected = {}
            for kind, depths in ((0, (1, 2, 4, 8, 16)), (2, (8, 16)), (3, (1, 2, 4, 8)),
                                 (4, (8, 16)), (6, (8, 16))):
                for depth in depths:
                    for interlace in (0, 1):
                        key = f"t{kind}_{depth}_{interlace}"
                        data, pixels = fixture(kind, depth, interlace)
                        expected[key] = pixels
                        (resources / (key + ".png")).write_bytes(data)
            small, expected["retina"] = fixture(4, 16, True, 1, 2)
            (resources / "retina@2x.png").write_bytes(small)
            invalid = []
            for i, data in enumerate(malformed()):
                invalid.append(f"bad{i}.png")
                (resources / invalid[-1]).write_bytes(data)
            app = root / "Image.app"
            subprocess.run([CLI, "app", "build", "-o", app, ROOT / "tests/guest/png.m",
                            "--resources", resources], capture_output=True, check=True)
            proc = subprocess.run([CLI, "exec", "--library-path", OUT / "guest", "--app", app,
                                   *expected, *invalid], timeout=25, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            pos = 0
            for key, pixels in expected.items():
                with self.subTest(key=key):
                    w, h, n = struct.unpack_from("<III", proc.stdout, pos)
                    self.assertEqual(w*h*4, len(pixels))
                    pos += 12
                    self.assertEqual(proc.stdout[pos:pos+len(pixels)], pixels)
                    pos += len(pixels)
                    plain = png_bytes(proc.stdout[pos:pos+n])
                    self.assertEqual(len(plain), len(pixels))
                    premul = bytearray(plain)
                    for i in range(0, len(plain), 4):
                        for j in range(3):
                            premul[i+j] = (plain[i+j]*plain[i+3]+127)//255
                    self.assertEqual(pixels, premul)
                    pos += n
            self.assertEqual(pos, len(proc.stdout))


if __name__ == "__main__":
    unittest.main()
