"""Check the ARM64 property list ABI against a second implementation."""
import datetime
from pathlib import Path
import plistlib
import struct
import subprocess
import unittest

TARGET = Path(__file__).resolve().parents[1] / "target"
GUEST = TARGET / "guest"


class Plists(unittest.TestCase):
    def convert(self, data, status=0):
        result = subprocess.run([TARGET / "arm64host", "--library-path", GUEST, GUEST / "binary.sim"],
                                input=data, capture_output=True, timeout=45)
        self.assertEqual(result.returncode, status, result.stderr[-1000:])
        if not status:
            self.assertTrue(result.stdout.startswith(b"bplist00"))
            return plistlib.loads(result.stdout)
        self.assertFalse(result.stdout)

    def test_scalars(self):
        obj = {"👋": [True, False, -1, -2**63, 2**63 - 1, 2**64 - 1, 3.125,
                     datetime.datetime(2014, 2, 17, 3, 22, 45, 500000),
                     b"", bytes(range(256)), "汉字", "\0embedded\0", [], {}, ["reused"] * 20]}
        self.assertEqual(self.convert(plistlib.dumps(obj, fmt=plistlib.FMT_BINARY)), obj)

    def test_32bit_offsets(self):
        obj = {f"key-{i}-üñî": [i, i*1.5, bytes(42), -i, 1 << (i % 64)] for i in range(1200)}
        self.assertEqual(self.convert(plistlib.dumps(obj, fmt=plistlib.FMT_BINARY)), obj)

    def test_xml(self):
        obj = {"a": [True, False, 17, "<example>"]}
        result = self.convert(plistlib.dumps(obj))
        self.assertEqual(result, obj)
        self.assertIs(result["a"][0], True)

    def test_malformed(self):
        data = plistlib.dumps({"a": 13}, fmt=plistlib.FMT_BINARY)
        cycle = b"bplist00\xa1\x00\x08" + struct.pack(">6xBBQQQ", 1, 1, 1, 0, 10)
        for bad in (b"bplist00", data[:-1], cycle, data[:-8] + b"\xff"*8, data[:-16] + b"\xff"*8 + data[-8:],
                    data[:8] + b"\x6f\x13" + b"\xff"*8 + data[18:]):
            with self.subTest(data=bad[:12]):
                self.convert(bad, 3)


if __name__ == "__main__":
    unittest.main()
