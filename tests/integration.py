"""Linux integration tests. No Apple SDK, device, network or systemd required."""
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import uuid

TARGET = Path(__file__).resolve().parents[1] / "target"
CLI = TARGET / "bloodx86sim"
RING = TARGET / "simfb"


def run(*args, **kwargs):
    return subprocess.run(args, capture_output=True, timeout=15, **kwargs)


class Integration(unittest.TestCase):
    def test_incremental_macho(self):
        with tempfile.TemporaryDirectory() as tmp:
            live = Path(tmp) / "test.live"
            image = Path(tmp) / "test.baot"
            guest = (CLI, "run-macho", "--demo")
            self.assertIn(b"jit_compiles=2", run(*guest, "--profile", live, check=True).stdout)
            build = (CLI, "aot", "maintain", "--demo", live, image)
            self.assertIn(b"reused=0", run(*build, check=True).stdout)
            first = image.read_bytes()
            # Drop one PC, then reintroduce it. Each update reuses only the intersection.
            trace = live.read_bytes()
            live.write_bytes(trace[:16])
            self.assertIn(b"reused=1", run(*build, check=True).stdout)
            self.assertIn(b"aot_hits=1", run(*guest, "--aot", image, check=True).stdout)
            live.write_bytes(trace)
            self.assertIn(b"reused=1", run(*build, check=True).stdout)
            self.assertIn(b"reused=2", run(*build, check=True).stdout)
            self.assertEqual(first, image.read_bytes())
            output = run(*guest, "--aot", image, check=True).stdout
            self.assertIn(b"Hello from ARM64 Mach-O", output)
            self.assertIn(b"jit_compiles=0, aot_hits=2", output)
            live.write_bytes(bytes(len(trace)))
            self.assertEqual(run(*build).returncode, 1)
            self.assertEqual(first, image.read_bytes())
            for offset in [16, 40, 48, 56, 72]:
                damaged = bytearray(first)
                struct.pack_into("<Q", damaged, offset, 2**64 - 1)
                image.write_bytes(damaged)
                self.assertEqual(run(*guest, "--aot", image).returncode, 1)

    def test_dyld_catalog(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "dyld_sim_shared_cache_arm64"
            cmd = (CLI, "aot", "images", path)
            for modern in (False, True):
                data = bytearray(1024)
                data[:16] = b"dyld_v1   arm64\0"
                struct.pack_into("<II", data, 16, 512 if modern else 256, 1)
                struct.pack_into("<II", data, 448 if modern else 24, 640, 2)
                struct.pack_into("<QQQ", data, 512 if modern else 256, 4096, 128, 768)
                struct.pack_into("<QQQII", data, 640, 4100, 0, 0, 704, 0)
                struct.pack_into("<QQQII", data, 672, 8192, 0, 0, 720, 0)
                data[704:709] = b"/one\0"
                data[720:725] = b"/two\0"
                path.write_bytes(data)
                self.assertEqual(run(*cmd, check=True).stdout,
                                 b"4100\t772\t/one\n8192\t-\t/two\n")
                struct.pack_into("<I", data, 664, 0xffffffff)
                path.write_bytes(data)
                self.assertEqual(run(*cmd).returncode, 1)

    def test_dyld_parallel_shards(self):
        with tempfile.TemporaryDirectory() as tmp:
            main = Path(tmp) / "dyld_sim_shared_cache_arm64"
            sub = Path(str(main) + ".01")
            output = Path(tmp) / "shards"
            base = 0x180000000

            def cache(addr):
                data = bytearray(4096)
                data[:16] = b"dyld_v1   arm64\0"
                struct.pack_into("<II", data, 16, 512, 1)
                struct.pack_into("<QQQ", data, 512, addr, 4096, 0)
                struct.pack_into("<8I", data, 1024, 0xfeedfacf, 0x0100000c, 0, 6, 1, 152, 0, 0)
                struct.pack_into("<II16sQQQQIIII", data, 1056, 0x19, 152, b"__TEXT",
                                 addr, 4096, 0, 4096, 5, 5, 1, 0)
                struct.pack_into("<16s16sQQ", data, 1128, b"__text", b"__TEXT", addr + 2048, 8)
                struct.pack_into("<II", data, 2048, 0xd2800020, 0xd65f03c0)
                return data

            data = cache(base)
            struct.pack_into("<II", data, 448, 640, 2)
            for i in range(2):
                struct.pack_into("<QQQII", data, 640 + i * 32, base + 4096 * i + 1024,
                                 0, 0, 704 + i * 8, 0)
            data[704:720] = b"/A.test\0/B.test\0"
            main.write_bytes(data)
            data = cache(base + 4096)
            sub.write_bytes(data)
            cmd = ("python3", TARGET.parent / "tools/dyld_aot.py", main, output, "-j", "2")
            self.assertEqual(json.loads(run(*cmd, check=True).stdout),
                             dict(blocks=2, skipped=0, shards=2, reused=0))
            manifest = output / "manifest.json"
            for entry in json.loads(manifest.read_text()):
                baot = (output / entry["file"]).read_bytes()
                self.assertEqual(struct.unpack_from("<Q", baot, 64)[0], entry["pc"])
                run(TARGET / "test_threads", output / entry["file"], str(entry["pc"]), "1", check=True)
            self.assertEqual(json.loads(run(*cmd, check=True).stdout)["reused"], 2)
            struct.pack_into("<I", data, 2048, 0xd2800040)
            sub.write_bytes(data)
            self.assertEqual(json.loads(run(*cmd, check=True).stdout)["reused"], 1)
            good = manifest.read_bytes()
            sub.write_bytes(b"broken")
            self.assertNotEqual(run(*cmd).returncode, 0)
            self.assertEqual(manifest.read_bytes(), good)

    def test_shared_ring(self):
        name = "/bx-" + uuid.uuid4().hex
        path = Path("/dev/shm" + name)
        self.addCleanup(path.unlink, missing_ok=True)
        frames = [bytes([i]) * 24 for i in range(10)]
        publish = (RING, "publish", name, "3", "2")
        self.assertEqual(run(*publish, input=b"".join(frames) + b"x").returncode, 1)
        self.assertNotEqual(run(*publish, input=frames[0]).returncode, 0)
        read = (RING, "snapshot", path)
        result = run(*read, check=True)
        self.assertEqual(result.stdout, frames[-1])
        self.assertIn(b"seq=10", result.stderr)
        with path.open("r+b") as f:
            f.seek(64 + 32)
            f.write(bytes(8))
        self.assertEqual(run(*read).returncode, 1)
        with path.open("r+b") as f:
            f.seek(12)
            f.write(b"\xff" * 4)
        self.assertEqual(run(*read).returncode, 2)

    def test_guardian_lifetime(self):
        # Wait for a real observation before ending our child. This avoids
        # assuming a specific scheduler or startup latency on CI workers.
        with subprocess.Popen(["sleep", "5"]) as child:
            with subprocess.Popen([CLI, "daemon", "watch", "20", "64", str(child.pid)],
                                  stdout=subprocess.PIPE, text=True) as guard:
                first = guard.stdout.readline()
                child.terminate()
                child.wait(timeout=3)
                rest, _ = guard.communicate(timeout=4)
                self.assertIn("tick=1", first)
                self.assertNotIn("ProcessGone", first)
                self.assertIn("ProcessGone", rest)
                self.assertEqual(guard.returncode, 0)

    def test_scope(self):
        with tempfile.TemporaryDirectory() as tmp:
            for tool in ["systemd-run", "systemctl"]:
                exe = Path(tmp) / tool
                exe.write_text("#!/bin/sh\nprintf '%s\\n' \"$@\"\n")
                exe.chmod(0o700)
            env = dict(os.environ, PATH=tmp)
            cmd = (CLI, "scope")
            result = run(*cmd, "run", "A-1", "640", "tool", "two words", env=env, check=True)
            self.assertEqual(result.stdout.splitlines(), [
                b"--user", b"--scope", b"--collect", b"--unit=bloodx86sim-A-1.scope",
                b"--property=MemoryMax=640M", b"--property=MemorySwapMax=0",
                b"--", b"tool", b"two words"])
            for action in ["status", "stop"]:
                self.assertIn(b"bloodx86sim-A-1.scope", run(*cmd, action, "A-1", env=env, check=True).stdout)
                self.assertEqual(run(*cmd, action, "*", env=env).returncode, 2)
            self.assertEqual(run(*cmd, "run", "A", "0", "tool", env=env).returncode, 2)

    def test_backend_args_and_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "test backend"
            exe.write_text("#!/usr/bin/env python3\nimport sys,json\n"
                           "print(json.dumps(sys.argv[1:]))\nsys.exit(23)\n")
            exe.chmod(0o700)
            env = dict(os.environ, BLOODX86SIM_BACKEND=str(exe))
            name = "Phone A"
            phone = ["--phone", name]
            cases = [
                (["create", name, "iPhone 16"], ["device", "create", "--model", "iPhone 16", name]),
                (["boot", name], ["start", name]),
                (["shutdown", name], ["stop", name]),
                (["install", name, "A B.app"], phone + ["install", "A B.app"]),
                (["launch", name, "org.demo", "$PATH"], phone + ["launch", "org.demo", "$PATH"]),
                (["io", name, "screenshot", "a.png"], phone + ["screenshot", "a.png"]),
            ]
            for args, expected in cases:
                result = run(CLI, "simctl", *args, env=env)
                self.assertEqual(result.returncode, 23)
                self.assertEqual(json.loads(result.stdout), expected)
            self.assertEqual(run(CLI, "simctl", "boot", env=env).returncode, 2)


if __name__ == "__main__":
    unittest.main()
