"""Cross-check ARM64 Foundation serialization using independent host readers."""
import json
from pathlib import Path
import plistlib
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
LIB = ROOT / "target/guest"
UID = plistlib.UID


def decode(archive):
    assert archive["$version"] == 100000 and archive["$archiver"] == "NSKeyedArchiver"
    objects = archive["$objects"]

    def follow(ref):
        assert isinstance(ref, UID)
        value = objects[ref.data]
        if not isinstance(value, dict):
            return value
        cls = objects[value["$class"].data]["$classname"]
        if cls == "NSNull":
            return None
        items = [follow(x) for x in value["NS.objects"]]
        if cls == "NSArray":
            return items
        assert cls == "NSDictionary"
        return dict(zip(map(follow, value["NS.keys"]), items, strict=True))

    return follow(archive["$top"]["root"])


def encode(objects, root=1):
    return plistlib.dumps({"$version": 100000, "$archiver": "NSKeyedArchiver",
                           "$objects": ["$null", *objects], "$top": {"root": UID(root)}},
                          fmt=plistlib.FMT_BINARY, sort_keys=False)


class Serialization(unittest.TestCase):
    def convert(self, mode, data, code=0):
        result = subprocess.run([ROOT / "target/arm64host", "--library-path", LIB,
                                 LIB / "serialization.sim", mode], input=data,
                                capture_output=True, timeout=20)
        self.assertEqual(result.returncode, code, (result.stderr[-480:], result.stdout[:160]))
        if code:
            self.assertFalse(result.stdout)
        return result.stdout

    def test_json(self):
        obj = {"z": "line\n/tab\t/\u0000inside", "单词": ["测试", "€", "🛰️", "\\\""],
               "a": [True, None, False, -2**63, 2**64 - 1, 1e-25, -0.03125, {}, []]}
        for ascii_only in (True, False):
            with self.subTest(ascii_only=ascii_only):
                src = json.dumps(obj, ensure_ascii=ascii_only).encode()
                result = self.convert("json", src)
                self.assertEqual(json.loads(result), obj)
                self.assertEqual(list(json.loads(result)), sorted(obj))
                self.assertIn(b"\n  ", result)
        for value in (None, False, "data", 255, -1234.568):
            self.assertEqual(json.loads(self.convert("scalar", json.dumps(value).encode())), value)

    def test_bad_json(self):
        samples = [b"", b"true", b"[+1]", b"[01]", b"[1.]", b"[-]", b"[1e]", b"[1e999]",
                   b"[NaN]", b'["\\ud800"]', b'["\\udc00"]', b'["\\u000x"]', b'["\xff"]',
                   b'["\x00"]', b"{}{}", b"[1,]", b'{"x":false,}', b'{"x":', b"[" * 70 + b"]" * 70]
        for src in samples:
            with self.subTest(src=src[:32]):
                self.convert("json", src, 3)

    def test_guest_keyed_archive(self):
        obj = {"values": ["repeat", True, None, "🚀", -14, 2**64 - 1, [1, 2, 3], {}, 3.25],
               "many": list(range(280))}
        raw = self.convert("archive", json.dumps(obj).encode())
        self.assertEqual(decode(plistlib.loads(raw)), obj)
        self.assertEqual(json.loads(self.convert("unarchive", raw)), obj)

    def test_host_keyed_archive(self):
        # A dictionary mapping two keys to the very same array.
        data = encode([{"$class": UID(2), "NS.keys": [UID(3), UID(4)], "NS.objects": [UID(5), UID(5)]},
                       {"$classname": "NSDictionary", "$classes": ["NSDictionary", "NSObject"]},
                       "a", "b", {"$class": UID(6), "NS.objects": [UID(7), UID(8)]},
                       {"$classname": "NSArray", "$classes": ["NSArray", "NSObject"]}, 32, "guest"])
        self.assertEqual(json.loads(self.convert("unarchive", data)), {"a": [32, "guest"], "b": [32, "guest"]})

    def test_bad_keyed_archive(self):
        cls = {"$classname": "NSArray", "$classes": ["NSArray", "NSObject"]}
        for obj in [encode([{}], 8), encode([{"$class": UID(2), "NS.objects": [UID(1)]}, cls]),
                    encode([{"$class": UID(2), "NS.objects": []}, {"$classname": "UnknownClass"}]),
                    encode([{"$class": UID(2), "NS.objects": [UID(55)]}, cls]),
                    encode([{"$class": UID(99)}]), encode([{"$class": "not a UID"}]), b"bad"]:
            with self.subTest(size=len(obj)):
                self.convert("unarchive", obj, 3)


if __name__ == "__main__":
    unittest.main()
