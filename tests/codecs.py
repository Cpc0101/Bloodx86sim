"""Offline buffer compatibility checks, plus optional independent LZFSE validation."""
import ctypes as c
import lzma
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
LZFSE = Path(os.environ.get('X86SIM_SRC', ROOT / 'external/x86sim')) / 'linux/arm64jit/third_party/lzfse'
LZ4, RAW, DEFLATE, XZ, FSE, LZVN, BROTLI = 0x100, 0x101, 0x205, 0x306, 0x801, 0x900, 0xb02


class Codecs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)

        def build(name, *sources):
            path = Path(tmp.name) / name
            subprocess.run(['clang', '-O2', '-fPIC', '-shared', *sources, '-ldl', '-o', path], check=True)
            return c.CDLL(str(path))

        lib = build('codecs.so', ROOT / 'runtime/codec.c', ROOT / 'runtime/entropy.c', ROOT / 'runtime/blocks.c')
        params = [c.c_void_p, c.c_size_t, c.c_void_p, c.c_size_t]
        cls.codec = lib.bx_codec
        cls.codec.argtypes = [c.c_uint, c.c_bool, *params]
        cls.codec.restype = c.c_size_t
        cls.stream = lib.bx_zstream
        cls.stream.argtypes, cls.stream.restype = params, c.c_bool
        if (LZFSE / 'lzfse_decode.c').exists():
            oracle = build('oracle.so', *(LZFSE / f for f in (
                'lzfse_decode.c', 'lzfse_decode_base.c', 'lzfse_fse.c', 'lzvn_decode_base.c')))
            cls.oracle = oracle.lzfse_decode_buffer
            cls.oracle.argtypes, cls.oracle.restype = [*params, c.c_void_p], c.c_size_t

    def apply(self, kind, encode, source, cap):
        dest = c.create_string_buffer(cap + 16)
        dest[cap:] = b'X' * 16
        n = self.codec(kind, encode, dest, cap, source, len(source))
        self.assertLessEqual(n, cap)
        self.assertEqual(dest[cap:], b'X' * 16)
        return dest[:n]

    def test_interchange(self):
        data = b'Blood guest' * 2048
        for kind in (LZ4, RAW, DEFLATE, XZ, FSE, LZVN, BROTLI):
            with self.subTest(kind=hex(kind)):
                packed = self.apply(kind, True, data, len(data))
                self.assertTrue(packed)
                self.assertLess(len(packed), len(data) // 4)
                self.assertEqual(self.apply(kind, False, packed, len(data)), data)
                self.assertFalse(self.apply(kind, True, data, 2))
                self.assertFalse(self.apply(kind, False, packed[:-1], len(data)))
                if kind == DEFLATE:
                    self.assertEqual(zlib.decompress(packed, wbits=-15), data)
                    self.assertEqual(self.apply(kind, False, zlib.compress(data)[2:-4], len(data)), data)
                if kind == XZ:
                    self.assertEqual(lzma.decompress(packed), data)
                    self.assertEqual(self.apply(kind, False, lzma.compress(data), len(data)), data)
        stream = zlib.compress(data)
        dest = c.create_string_buffer(len(data))
        self.assertTrue(self.stream(dest, len(data), stream, len(stream)))
        self.assertEqual(dest.raw, data)
        self.assertFalse(self.stream(dest, len(data), stream + b'-', len(stream) + 1))
        self.assertFalse(self.stream(dest, len(data), stream[:-1] + bytes([stream[-1] ^ 1]), len(stream)))

    def test_lzvn_forms(self):
        # Literal + short distance; reuse that distance; medium distance; end.
        packed = b'@\x01aFz\xa0\x04\0\x06' + b'\0' * 7
        self.assertEqual(self.apply(LZVN, False, packed, 11), b'aaaazzzzzzz')
        for i in range(len(packed)):
            self.assertFalse(self.apply(LZVN, False, packed[:i], 11))
        for invalid in (b'\x00\x01', b'\xf3', b'\x07\0\0', b'\x70', b'\xd7', b'\x1e'):
            self.assertFalse(self.apply(LZVN, False, invalid + b'\x06' + b'\0' * 7, 64))

    def test_boundaries(self):
        rng = random.Random(127)
        for size in (1, 3, 10, 15, 16, 17, 270, 271, 272, 65535, 65536, 65537, 135000):
            for raw in (rng.randbytes(size), (rng.randbytes(19) * (size // 19 + 1))[:size]):
                for kind in (LZVN, FSE, LZ4):
                    with self.subTest(kind=kind, size=size):
                        packed = self.apply(kind, True, raw, size * 2 + 48)
                        self.assertEqual(self.apply(kind, False, packed, size), raw)
                        self.assertFalse(self.apply(kind, False, packed, size - 1))

    def test_legacy_entropy(self):
        # V1 has fixed-width frequencies. A single symbol for each
        # component needs no state bits. Block 2 refers to prior output.
        def fixed(l, m, d):
            h = bytearray(772)
            struct.pack_into("<4sIIIIII", h, 0, b"bvx1", l + m, 8, 4 if l else 0, 1, 0, 8)
            for i, f in ((l, 64), (20+m, 64), (40+d, 256), (104+65, 1024)):
                struct.pack_into("<H", h, 50 + i * 2, f)
            return bytes(h) + bytes(8)
        data = fixed(1, 10, 1) + fixed(0, 7, 3) + b"bvx$"
        self.assertEqual(self.apply(FSE, False, data, 18), b"A" * 18)
        if hasattr(self, "oracle"):
            ref = c.create_string_buffer(19)
            self.assertEqual(self.oracle(ref, 19, data, len(data), None), 18)
            self.assertEqual(ref[:18], b"A" * 18)
        for offset, value in ((44, 64), (46, 99), (48, 256), (32, 1024),
                              (52, 65), (40, 1), (28, 65535), (24, 7), (12, 3)):
            broken = bytearray(data)
            struct.pack_into("<H", broken, offset, value)
            self.assertFalse(self.apply(FSE, False, bytes(broken), 18))
        self.assertFalse(self.apply(FSE, False, fixed(1, 5, 2) + b"bvx$", 6))

    def test_entropy_encoding(self):
        rng = random.Random(0x417)
        for n in (4096, 32768, 65536, 65537, 131073, 723471):
            raw = bytes(rng.randrange(8) for _ in range(n))
            packed = self.apply(FSE, True, raw, n)
            self.assertEqual(packed[:4], b"bvx2")
            self.assertEqual(self.apply(FSE, False, packed, n), raw)
            self.assertEqual(self.apply(FSE, True, raw, len(packed)), packed)
            self.assertFalse(self.apply(FSE, True, raw, len(packed)-1))
            if hasattr(self, "oracle"):
                dest = c.create_string_buffer(n+1)
                self.assertEqual(self.oracle(dest, n+1, packed, len(packed), None), n)
                self.assertEqual(dest[:n], raw)
        for i in range(32, 312):
            self.assertFalse(self.apply(FSE, False, packed[:i], n))

    def test_reference_entropy(self):
        if not hasattr(self, "oracle"):
            self.skipTest("pinned LZFSE decoder unavailable")
        fixtures = LZFSE.parents[3] / "tests/dev/fixtures/appintentsmeta"
        for case in ("min", "nnw", "probeD"):
            encoded = (fixtures / case / "golden/Metadata.appintents/nlu/nlu.lzfse").read_bytes()
            self.assertEqual(encoded[:4], b"bvx2")
            size = struct.unpack_from("<I", encoded, 4)[0]
            result = c.create_string_buffer(size + 1)
            self.assertEqual(self.oracle(result, size + 1, encoded, len(encoded), None), size)
            actual = self.apply(FSE, False, encoded, size)
            self.assertEqual(len(actual), size, case)
            self.assertEqual(actual, result[:size])
            self.assertFalse(self.apply(FSE, False, encoded, size - 1))
            self.assertFalse(self.apply(FSE, False, encoded[:-1], size))
            self.assertFalse(self.apply(FSE, False, encoded + b"x", size))

    def test_reference(self):
        if not hasattr(self, 'oracle'):
            self.skipTest('pinned LZFSE decoder unavailable')
        rng = random.Random(256)
        for n in (1, 4, 16, 271, 1024, 65536, 201037):
            raw = rng.randbytes(n // 2) + b'X' * (n - n // 2)
            for kind in (LZVN, FSE):
                encoded = self.apply(kind, True, raw, n * 2 + 64)
                if kind == LZVN:
                    encoded = b'bvxn' + struct.pack('<II', n, len(encoded)) + encoded + b'bvx$'
                dest = c.create_string_buffer(n + 1)
                self.assertEqual(self.oracle(dest, n + 1, encoded, len(encoded), None), n)
                self.assertEqual(dest[:n], raw)


if __name__ == '__main__':
    unittest.main()
