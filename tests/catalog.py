"""Exercise the real Blood loader, sparse RAM, JIT and per-image shared AOT together."""
import json
import os
from pathlib import Path
import select
import shutil
import struct
import subprocess
import tempfile
import unittest

from guest.cache import cache_fixture
from standalone import CLI, HOST, link


@unittest.skipUnless(shutil.which("ld64.lld"), "requires ld64.lld")
class Catalog(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name)
        self.cache, self.program = cache_fixture(self.directory)
        self.out = self.directory / "target with spaces"
        self.manifest = self.out / "manifest.json"
        self.live = self.directory / "launch.live"
        self.env = {k: v for k, v in os.environ.items()
                    if not k.startswith(("BLOODX86SIM_", "X86SIM_A64_"))}
        self.env.update(BLOODX86SIM_SHARDS=str(self.out),
                        BLOODX86SIM_DYLD_CACHE=str(self.cache), BLOODX86SIM_STATS="1")

    def build(self, *args, source=None, valid=True):
        cmd = [CLI, "aot", "cache", source or self.cache, self.out, "-j", "2", *args]
        result = subprocess.run(cmd, capture_output=True, timeout=40)
        if valid:
            self.assertEqual(result.returncode, 0, result.stderr)
            return json.loads(result.stdout)
        self.assertNotEqual(result.returncode, 0)

    def execute(self, status=0, **env):
        result = subprocess.run([HOST, self.program], capture_output=True, timeout=10,
                                env=dict(self.env, **env))
        self.assertEqual(result.returncode, status, result.stderr)
        if not status:
            return json.loads(result.stderr)

    def test_feedback(self):
        self.assertEqual(self.build("--index-only")["blocks"], 0)
        cold = self.execute(BLOODX86SIM_SHARD_PROFILE=str(self.live))
        self.assertEqual(cold["aot_hits"], 0)
        self.assertEqual(cold["shards"], 0)
        args = ("--live", self.live, "--idle", "--hot-only")
        self.assertEqual(self.build(*args)["blocks"], 2)
        self.assertEqual(self.build(*args)["reused"], 2)
        hot = self.execute()
        self.assertEqual(hot["shards"], 2)
        self.assertEqual(hot["aot_hits"], 2)
        self.assertEqual(hot["jit_compiles"] + 2, cold["jit_compiles"])
        self.assertEqual(hot["instructions"], cold["instructions"])
        self.assertEqual(hot["shards_rejected"], 0)
        self.assertGreater(hot["shard_bytes"], 0)
        before = self.manifest.read_bytes()
        self.live.write_bytes(bytes(16))
        self.build(*args, valid=False)
        self.assertEqual(before, self.manifest.read_bytes())
        self.execute(126, BLOODX86SIM_SHARD_PROFILE=str(self.manifest))
        self.assertEqual(before, self.manifest.read_bytes())

    def test_watch_live(self):
        folder = self.directory / "profiles"
        cmd = [CLI, "aot", "cache", self.cache, self.out, "--watch-live", folder, "--limit", "1"]

        def line(stream):
            self.assertTrue(select.select([stream], [], [], 10)[0], "maintainer did not respond")
            return stream.readline()

        with subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as worker:
            try:
                self.assertEqual(json.loads(line(worker.stdout))["blocks"], 0)
                live = folder / "startup.live"
                self.assertEqual(self.execute(BLOODX86SIM_SHARD_PROFILE=str(live))["aot_hits"], 0)
                self.assertEqual(json.loads(line(worker.stdout))["blocks"], 1)
                self.assertEqual(self.execute()["aot_hits"], 1)
                before = self.manifest.read_bytes()
                other = folder / "other.resident.live"
                other.write_bytes(bytes(16))
                self.assertIn(b"retaining previous catalog", line(worker.stderr))
                self.assertEqual(self.manifest.read_bytes(), before)
                missed = next(x["pc"] for x in json.loads(before) if not x["blocks"])
                temp = folder / "writing"
                temp.write_bytes(live.read_bytes()[:8] + struct.pack("<Q", missed))
                temp.replace(other)
                self.assertEqual(json.loads(line(worker.stdout))["blocks"], 1)
                hot = [x["pc"] for x in json.loads(self.manifest.read_text()) if x["blocks"]]
                self.assertEqual(hot, [missed])
                self.assertEqual(self.execute()["aot_hits"], 1)
            finally:
                worker.terminate()
                worker.wait(timeout=5)

    def test_resident_budget(self):
        self.build("--index-only")
        self.execute(BLOODX86SIM_SHARD_PROFILE=str(self.live))
        a, b = json.loads(self.manifest.read_text())
        resident = self.directory / "resident.live"
        prefix = self.live.read_bytes()[:8]
        self.live.write_bytes(prefix + struct.pack("<3Q", *[a["pc"]] * 3))
        resident.write_bytes(prefix + struct.pack("<Q", b["pc"]))
        result = self.build("--hot-only", "--live", self.live, "--resident", resident, "--limit", "1")
        self.assertEqual(result["blocks"], 1)
        self.assertEqual([item["blocks"] for item in json.loads(self.manifest.read_text())], [0, 1])
        self.assertEqual(self.execute()["aot_hits"], 1)

    def test_corrupt_code_rejected(self):
        self.build()
        items = json.loads(self.manifest.read_text())
        shard = self.out / items[0]["file"]
        original = shard.read_bytes()
        data = bytearray(original)
        data[-1] ^= 1
        shard.write_bytes(data)
        stats = self.execute()
        self.assertEqual([stats["shards_rejected"], stats["aot_hits"]], [1, 1])
        self.assertEqual(self.build()["reused"], 1)
        self.assertEqual(shard.read_bytes(), original)
        items[1]["source"] = "0" * 64
        self.manifest.write_text(json.dumps(items))
        self.assertEqual(self.execute()["shards_rejected"], 1)
        items[1]["pc"] = items[0]["pc"]
        self.manifest.write_text(json.dumps(items))
        self.execute(126)
        items[0]["file"] = "../unexpected.baot"
        self.manifest.write_text(json.dumps(items[:1]))
        self.execute(126)

    def test_standalone_and_placement(self):
        # A jump directly into the middle of the linear second block needs
        # a new entry from the profile. The executable does not need dyld.
        program = link(self.directory, "with spaces", """
            b enter
            mov x0,#1
        enter:
            mov x0,#0
            ret
        """)
        self.program = program
        del self.env["BLOODX86SIM_DYLD_CACHE"]
        self.build("--image", source=program)
        cold = self.execute(BLOODX86SIM_SHARD_PROFILE=str(self.live))
        self.assertGreater(cold["jit_compiles"], 0)
        self.build("--image", "--live", self.live, source=program)
        hot = self.execute()
        self.assertEqual(hot["jit_compiles"], 0)
        self.assertEqual(hot["aot_hits"], 2)
        placement = self.directory / "placement.txt"
        placement.write_text(f"100000000 100000 {program.stat().st_size} 1234 {program.name}\n")
        self.assertEqual(self.build("--placement", placement, "--live", self.live,
                                    source=self.directory)["reused"], 1)
        self.assertEqual(self.execute()["jit_compiles"], 0)
        placement.write_text("100000000 ../unavailable\n")
        self.build("--placement", placement, source=self.directory, valid=False)


if __name__ == "__main__":
    unittest.main(verbosity=2)
