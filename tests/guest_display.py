"""Load original x86Sim shims and verify frames emitted by guest code."""
import json
import os
import plistlib
import shutil
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import unittest
import uuid

from standalone import CLI, ROOT, link, run

APP = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
SFB = APP / "host/simfb/arm64/SimFramebuffer.framework"
GUEST = ROOT / "target/guest"


class GuestDisplay(unittest.TestCase):
    def test_xcrt(self):
        shim = APP / "host/xcrt/arm64/libxcrtshim.dylib"
        symbol = "_$ss042_stdlib_isOSVersionAtLeastOrVariantVersiondE0yBi1_Bw_BwBwBwBwBwtF"
        with tempfile.TemporaryDirectory() as tmp:
            src = f"bl {symbol}\nsub w0,w0,#1\nmov x16,#1\nsvc #0x80"
            program = link(Path(tmp), "shim", src, "-fixup_chains", str(shim))
            result = run(CLI, "exec", "--stats", "--dyld-trace", "--library-path", shim.parent, program)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(bytes(shim), result.stderr)
            self.assertGreater(json.loads(result.stderr.splitlines()[-1])["instructions"], 4)

    def test_netprobe(self):
        # Unconnected stream sockets must not inherit a closed socket's EOF.
        # This is entirely inside the guest. There is no Linux listener.
        result = run(CLI, "exec", "--library-path", GUEST, "--load-dylib",
                     "/usr/lib/system/libsystem_blocks.dylib", APP / "tests/arm64/netprobe.sim", "127.0.0.1")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b"raw: before connect: 0 events", result.stdout)
        self.assertIn(b"raw: connect -1 errno 61", result.stdout)
        self.assertNotIn(b"BAD", result.stdout)
        self.assertEqual(result.stdout.count(b"read source fired 0 time(s) before connect"), 5)

    def test_display(self):
        name = "/bx-display-" + uuid.uuid4().hex + ".ring"
        path = Path("/dev/shm" + name)
        self.addCleanup(path.unlink, missing_ok=True)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("BLOODX86SIM_", "X86SIM_A64_", "SIMULATOR_", "SIMFB_"))}
        env.update(SIMULATOR_MAINSCREEN_WIDTH="190", SIMULATOR_MAINSCREEN_HEIGHT="96",
                   SIMFB_HZ="0", SIMFB_LAZY_MS="0", SIMFB_RING_IDLE_MS="0")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        bundle = Path(tmp.name) / "Display Demo.app"
        libs = bundle / "Frameworks"
        libs.mkdir(parents=True)
        (bundle / "Info.plist").write_bytes(plistlib.dumps(dict(
            CFBundleExecutable="Demo", CFBundleIdentifier="org.example.Display",
            CFBundlePackageType="APPL", CFBundleSupportedPlatforms=["iPhoneSimulator"]),
            fmt=plistlib.FMT_BINARY))
        shutil.copyfile(GUEST / "display.sim", bundle / "Demo")
        for lib in ("CoreFoundation", "CoreGraphics", "IOSurface", "libobjc.A.dylib", "libunwind.dylib", "libsystem_blocks.dylib"):
            shutil.copyfile(GUEST / lib, libs / lib)
        args = [CLI, "exec", "--library-path", f"{libs}:{SFB}", "--frame-ring", name,
                "--load-dylib", "@executable_path/Frameworks/libsystem_blocks.dylib", "--stats",
                "--dyld-trace", "--app", bundle]
        with tempfile.TemporaryFile() as log, subprocess.Popen(
                args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, env=env) as p:
            try:
                for frame in range(1, 5):
                    token = bytes([frame])
                    self.assertTrue(select.select([p.stdout], [], [], 10)[0], "no presentation callback")
                    self.assertEqual(p.stdout.read(1), token)
                    deadline = time.monotonic() + 5
                    while True:
                        if path.exists():
                            info = json.loads(run(CLI, "frame", "info", path, check=True).stdout)
                            if info["copied"] >= frame:
                                break
                        self.assertLess(time.monotonic(), deadline, "shared frame not published")
                        time.sleep(.01)
                    self.assertEqual([info[k] for k in ("width", "height", "stride", "seq", "submits", "copied")],
                                     [190, 96, 768, frame, frame, frame])
                    pixels = run(CLI, "frame", "snapshot", path, check=True).stdout
                    expected = b"".join(bytes((x, y, frame * 41, 255)) for y in range(96) for x in range(190))
                    self.assertEqual(pixels, expected)
                    p.stdin.write(token)
                    p.stdin.flush()
                self.assertEqual(p.wait(timeout=10), 0)
                log.seek(0)
                data = log.read()
                self.assertIn(bytes(SFB / "SimFramebuffer"), data)
                self.assertIn(b"simfb: frame 1 190x96", data)
                stats = json.loads(data.splitlines()[-1])
                self.assertGreater(stats["instructions"], 100000)
                self.assertGreater(stats["jit_hits"], 0)
            except BaseException:
                if p.poll() is None:
                    p.kill()
                    p.wait()
                log.seek(0)
                sys.stderr.buffer.write(log.read()[-2400:])
                raise


if __name__ == "__main__":
    unittest.main()
