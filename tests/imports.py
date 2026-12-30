"""Exercise both Mach-O binding formats and the import-only loader index."""
import ctypes
from pathlib import Path
import re
import shutil
import struct
import tempfile
import unittest

from standalone import HOST, ROOT, link, run, system_stub


@unittest.skipUnless(shutil.which("ld64.lld"), "requires ld64.lld")
class Imports(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib = ctypes.CDLL(str(ROOT / "target/libblood_arm64jit.so"))
        cls.lib.bloodx86_image_imports.argtypes = [ctypes.c_void_p, ctypes.c_size_t] * 2
        cls.lib.bloodx86_image_imports.restype = ctypes.c_int32

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.stub = system_stub(self.tmp, ["puts", "strlen"])
        self.stub.write_text(self.stub.read_text().replace("_puts,", "_puts, dyld_stub_binder,"))

    def requests(self, image):
        decode = self.lib.bloodx86_image_imports
        small = ctypes.create_string_buffer(b"!" * 32)
        count = decode(image, len(image), small, 31)
        self.assertGreater(count, 1)
        self.assertEqual(small.raw[16:32], b"!" * 16)
        table = ctypes.create_string_buffer(count * 16)
        self.assertEqual(decode(image, len(image), table, len(table)), count)
        self.assertEqual(table.raw[:16], small.raw[:16])
        return [(ordinal, weak, offset, image[offset:image.index(0, offset)])
                for ordinal, weak, offset in struct.iter_unpack("<IIQ", table.raw)]

    def test_formats_and_offsets(self):
        source = self.tmp / "imports.c"
        source.write_text('extern int puts(const char *); extern unsigned long strlen(const char *);\n'
                          'int main(int n,char **v){ puts("loaded");return n && strlen(v[0]) ? 0 : 1;}\n')
        for style in ("-fixup_chains", "-no_fixup_chains"):
            with self.subTest(style=style):
                exe = link(self.tmp, "program", source, style, self.stub)
                thin = exe.read_bytes()
                records = self.requests(thin)
                self.assertIn((1, 0, b"_puts"), {(o, w, name) for o, w, _, name in records})
                self.assertIn((1, 0, b"_strlen"), {(o, w, name) for o, w, _, name in records})
                fat = struct.pack(">7I", 0xcafebabe, 1, 0x100000c, 0, 16384, len(thin), 14)
                image = fat.ljust(16384, b"\0") + thin
                self.assertEqual(self.requests(image), [(o, w, off + 16384, name)
                                                        for o, w, off, name in records])
                exe.write_bytes(image)
                self.assertEqual(run(HOST, exe, check=True).stdout, b"loaded\n")
                broken = bytearray(image)
                for _, _, off, name in self.requests(image):
                    if name == b"_puts":
                        broken[off:off + len(name)] = b"_oops"
                exe.write_bytes(broken)
                result = run(HOST, "--dyld-trace", exe)
                self.assertEqual(result.returncode, 126)
                self.assertIn(b"unresolved import _oops (ordinal 1)", result.stderr)
                self.assertFalse(result.stdout)

    def test_demand_index_and_weak(self):
        # More than 64 requests exercises the dynamic table path. The
        # executable only consumes a fraction of its dependency's exports.
        lib = self.tmp / "lib.c"
        lib.write_text("".join(f"int f{i}(void){{return {i};}}\n" for i in range(2048)))
        libpath = link(self.tmp, "values.dylib", lib, "-dylib", "-install_name",
                       "@executable_path/values.dylib", "-fixup_chains")
        source = self.tmp / "imports.c"
        source.write_text("".join(f"extern int f{i}(void);\n" for i in range(85)) +
                          "extern int maybe(void) __attribute__((weak_import));\n"
                          "int main(void){return maybe || " +
                          "+".join(f"f{i}()" for i in range(85)) + "!=3570;}")
        stub = system_stub(self.tmp, ["maybe"])
        image = link(self.tmp, "main", source, "-fixup_chains", libpath, stub)
        self.assertIn((1, b"_maybe"), [(w, name) for _, w, _, name in self.requests(image.read_bytes())])
        proc = run(HOST, "--dyld-trace", image)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        match = re.search(rb"image 0 linked 85 of 86 imports \((\d+) bytes\)", proc.stderr)
        self.assertIsNotNone(match, proc.stderr)
        self.assertLess(int(match[1]), 2048)

    def test_flat_lookup_and_reexport(self):
        source = self.tmp / "main.c"
        source.write_text("extern int leaf(void); int main(void){return leaf();}")
        leaf_source = self.tmp / "leaf.c"
        leaf_source.write_text("int leaf(void) {return 19;}")
        leaf = link(self.tmp, "leaf.dylib", leaf_source, "-dylib", "-install_name",
                    "@executable_path/leaf.dylib", "-fixup_chains")
        shim = self.tmp / "shim.c"
        shim.write_text("int another(void) { return 0; }")
        parent = link(self.tmp, "parent.dylib", shim, "-dylib", "-install_name",
                      "@executable_path/parent.dylib", "-fixup_chains", "-reexport_library", leaf)
        image = link(self.tmp, "main", source, "-fixup_chains", parent, "-L" + str(self.tmp))
        self.assertEqual(run(HOST, image).returncode, 19)
        image = link(self.tmp, "dynamic", source, "-fixup_chains", "-undefined", "dynamic_lookup")
        self.assertEqual(run(HOST, image).returncode, 126)
        self.assertEqual(run(HOST, "--load-dylib", "@executable_path/parent.dylib", image).returncode, 19)


if __name__ == "__main__":
    unittest.main()
