"""Check opt-in PIC libobjc probes with an LLVM-linked Simulator dylib."""
import json
from pathlib import Path
import shutil
import tempfile
import unittest

from standalone import HOST, GUEST, link, run, system_stub


@unittest.skipUnless(shutil.which("ld64.lld"), "requires LLVM Darwin linker")
class MessageSend(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.tmp = Path(d.name)

    def test_high16(self):
        library = link(self.tmp, "libobjc.A.dylib", """
            ret
        .globl _objc_msgSend
        _objc_msgSend:
            mov x0, #99
            ret
        """, "-dylib", "-install_name", "@rpath/libobjc.A.dylib", "-fixup_chains")
        image = link(self.tmp, "message", GUEST / "message.c", "-fixup_chains",
                     "-rpath", "@executable_path", str(library), str(system_stub(self.tmp, ["usleep"])))
        self.assertEqual(run(HOST, image).returncode, 99)
        opts = (HOST, "--objc-cache", "high16", "--stats")
        fast = run(*opts, image)
        self.assertEqual(fast.returncode, 42, fast.stderr)
        self.assertGreater(json.loads(fast.stderr)["jit_hits"], 0)
        for n in ("0", "2"):
            full = run(*opts, "--compilers", n, image, "cases")
            self.assertEqual(full.returncode, 0, full.stderr)
            self.assertEqual(json.loads(full.stderr)["parallel_batches"], 0)
            resumed = run(*opts, "--compilers", n, "--trim-idle-ms", "1", image, "cases", "wait")
            self.assertEqual(resumed.returncode, 0, resumed.stderr)
            self.assertEqual(json.loads(resumed.stderr)["idle_trims"], 1)

    def test_missing_or_invalid_layout(self):
        image = link(self.tmp, "plain", "mov x0,#0\nret")
        self.assertEqual(run(HOST, "--objc-cache", "unknown", image).returncode, 126)
        missing = run(HOST, "--objc-cache", "high16", image)
        self.assertEqual(missing.returncode, 126)
        self.assertIn(b"export not found", missing.stderr)


if __name__ == "__main__":
    unittest.main()
