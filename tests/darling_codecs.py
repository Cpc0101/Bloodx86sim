"""Compile Darling's unmodified buffer and stream tests as ARM64 Simulator programs."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("X86SIM_SRC", ROOT / "external/x86sim")) / "external/darling/tests/src"
LIB = ROOT / "guest"


class DarwinCodecs(unittest.TestCase):
    def run_guest(self, name):
        with tempfile.TemporaryDirectory() as d:
            work = Path(d)
            # Only declarations for system includes. Every function under
            # test goes through the normal guest Mach-O bindings.
            for h in ("stdlib", "string"):
                (work / (h + ".h")).write_text('#include "guest.h"\n')
            (work / "stdio.h").write_text(
                '#include "guest.h"\nextern void *__stderrp, *__stdoutp;\n'
                '#define stderr __stderrp\n#define stdout __stdoutp\n'
                'extern int printf(const char *, ...), fprintf(void *, const char *, ...);\n'
                'extern int sprintf(char *, const char *, ...);\n')
            obj, image = work / "test.o", work / "test.sim"
            subprocess.run(["clang", "-target", "arm64-apple-ios17.0-simulator", "-ffreestanding",
                            "-fno-stack-protector", "-O2", "-I", LIB, "-I", work, "-c",
                            SOURCE / (name + ".c"), "-o", obj], check=True)
            subprocess.run(["ld64.lld", "-arch", "arm64", "-platform_version", "ios-simulator",
                            "17.0", "17.0", "-fixup_chains", "-o", image, obj,
                            LIB / "libcompression.tbd", LIB / "libSystem.tbd"], check=True)
            result = subprocess.run([ROOT / "target/arm64host", image], timeout=90, capture_output=True)
            self.assertEqual(result.returncode, 0, (result.stdout[:2000], result.stderr[:2000]))

    def test_buffer(self):
        self.run_guest("compression_buffer")

    def test_lzfse(self):
        self.run_guest("compression_stream_lzfse")

    def test_lz4(self):
        self.run_guest("compression_lz4_lzma")

    def test_brotli(self):
        self.run_guest("compression_stream_brotli")


if __name__ == "__main__":
    unittest.main()
