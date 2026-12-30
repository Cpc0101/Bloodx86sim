"""Optional regression tests using unmodified, locally installed x86Sim guests.

Only the ARM64 Mach-O binaries and their text oracles are read from the
installation. No upstream runtime, CPU backend, or Apple SDK is loaded.
"""
import os
import re
import struct
import sys
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "target/arm64host"
APP = Path(os.environ.get("BX_APP", Path.home() / ".local/share/x86sim/app/0.23.0"))
GUEST = APP / "tests/arm64"


class Upstream(unittest.TestCase):
    def guest(self, name, *args, code=0, timeout=60, settings=None):
        path = GUEST / (name + ".sim")
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("BLOODX86SIM_", "X86SIM_A64_"))}
        if settings:
            env.update(settings)
        result = subprocess.run([HOST, path, *args], capture_output=True, timeout=timeout, env=env)
        self.assertEqual(result.returncode, code, (result.stdout[-1024:], result.stderr[-1024:]))
        return result.stdout

    def test_decmpfs(self):
        output = self.guest("decmpfs", "/tmp")
        self.assertEqual(output.count(b", ok\n"), 8)
        self.assertIn(b"decmpfs: 0 failed", output)
        self.assertIn(b"flag kept no", output)

    def test_hello(self):
        out = self.guest("hello", "one", "two", code=7)
        self.assertIn(b"hello from arm64: x86sim 42 -1234567890123 3.250 argc=3", out)
        self.assertIn(os.fsencode(GUEST / "hello.sim"), out)

    def test_scalar_and_vector(self):
        self.assertIn(b"hash 4e29bcb4 cmp 1 0", self.guest("fp16"))
        self.assertEqual(self.guest("fp16v").strip(), b"fp16v hash 4896cfc7 maxv 9")
        self.assertEqual(self.guest("fused").count(b" fused\n"), 6)

    def test_bit_exact(self):
        for name in ("fp16x", "qrshl", "dualbind"):
            with self.subTest(name=name):
                self.assertEqual(self.guest(name), (GUEST / (name + ".expected")).read_bytes())

    def test_threads(self):
        self.assertRegex(self.guest("threads"), rb"counter 800000 .*cas 1600000 .*locked 1960 .*joins 100 .*flag [1-4]")
        self.assertIn(b"0 wrong parent views OK\nPASS", self.guest("threadstack"))
        self.assertIn(b"getstaterun: ok", self.guest("getstaterun"))
        self.assertIn(b"hits 48000 (want 48000) iallus 240", self.guest("icstress"))
        self.assertIn(b"fusestress OK", self.guest("fusestress"))

    def test_signals(self):
        mask = self.guest("sigmaskprobe")
        self.assertIn(b"SEGV 1 BUS 1", mask)
        self.assertIn(b"inherited child sum 6000", mask)
        self.assertIn(b"blocked thread sum 6000", mask)
        self.assertIn(b"bad 0 pc ok handler-query ok", self.guest("signals"))
        jump = self.guest("sigjmp")
        self.assertNotIn(b"FAIL", jump)
        self.assertIn(b"20000 times\nsigjmp ok", jump)

    def test_child_processes(self):
        settings = {"BLOODX86SIM_CHILDREN": "1"}
        result = self.guest("sigpause", "20", settings=settings)
        self.assertIn(b"20 rounds, 0 hung, 0 with another status", result)
        signals = self.guest("usr1dfl", settings=settings)
        self.assertEqual(signals.count(b"ok  "), 4)
        self.assertIn(b"status 0x1e", signals)
        self.assertIn(b"status 0x700", signals)
        memory = self.guest("oolfree", settings=settings)
        self.assertNotIn(b"BAD", memory)
        self.assertEqual(memory.count(b"0 of 32 neighbours lost"), 2)
        self.assertIn(b"0 of 6 processes died or hung", memory)
        stress = self.guest("forkstress", "12", "4", settings=settings)
        self.assertEqual(stress.strip(), b"forkstress: 12 forks, 0 hung")

    def test_interrupted_calls(self):
        result = self.guest("sigblock", "2", settings={"BLOODX86SIM_CHILDREN": "2"}, timeout=90)
        self.assertEqual(result.count(b"without the handler"), 19)
        self.assertIn(b"19200 of 19200", result)
        self.assertNotIn(b"BAD", result)
        self.assertIn(b"sigblock: 0 calls differ", result)

    def test_thread_lifetime(self):
        self.assertIn(b"PASS", self.guest("smallstack"))
        self.assertNotIn(b"SURVIVED", self.guest("stackovf", code=139))
        self.assertIn(b"destructors ran: dynamic static", self.guest("tsdorder"))
        self.assertIn(b"hits 128000 (want 128000)", self.guest("sharestress"))
        for platform in ("tvos", "watchos", "xros"):
            with self.subTest(platform=platform):
                self.assertIn(b"hits 48000 (want 48000) iallus 240",
                              self.guest("icstress-" + platform))

    def test_kernel_parity(self):
        out = self.guest("kparity", settings={"BLOODX86SIM_CHILDREN": "2"})
        self.assertNotIn(b"BAD", out)
        self.assertEqual(out.count(b"ok  "), 16)

    def test_mach_suspension(self):
        self.assertIn(b"0 stalls, 0 errors", self.guest("suspstress", "0.5", "3", "3000", "3"))
        gc = self.guest("gcsuspend", "1", "7")
        self.assertIn(b"0 errors, 0 wrong results, 0 stalls", gc)
        self.assertIn(b"gcsuspend: ok", gc)
        stress = self.guest("intrstack", "1", "1", "2", "world,signals")
        self.assertRegex(stress, rb"intrstack: [1-9]\d* calls, [1-9]\d* messages, [1-9]\d* suspensions")

    def test_process_identity(self):
        identity = self.guest("procident")
        self.assertIn(b"platform rc=4 value=7", identity)
        self.assertIn(b"uuid rc=56 own=yes", identity)
        self.assertIn(b"PASS", identity)
        self.assertEqual(self.guest("cpufreqprobe").count(b"rc=-1 errno=2 len=0x7ffff3865fdd"), 2)
        model = self.guest("hwmodelprobe", settings={"SIMULATOR_MODEL_IDENTIFIER": "TestDevice,1",
                                                     "SIMULATOR_RUNTIME_BUILD_VERSION": "TestBuild"})
        self.assertEqual(model.count(b'value="TestDevice,1" small rc=-1 errno=12'), 2)
        self.assertIn(b'value="TestBuild"', model)
        self.assertIn(b"hw.nosuchkey   rc=-1 errno=2", model)

    def test_virtual_memory(self):
        self.assertIn(b"PASS", self.guest("gheapzero"))
        self.assertIn(b"0 wrong results: ok", self.guest("codefill", "1024"))
        self.assertIn(b"memshare: ok", self.guest("memshare"))
        self.assertIn(b"ringshare: ok", self.guest("ringshare"))
        # The upstream second phase expects stale address-only translations
        # at startup. Blood keys AOT by image and never persists anonymous
        # code, so the new function must return 11 immediately.
        self.assertIn(b"icreach: seeded, 10", self.guest("icreach", "seed"))
        self.assertIn(b"icreach: before 11:", self.guest("icreach", code=2))

    def test_ipc(self):
        self.assertIn(b"oolprobe: 0 failed", self.guest("oolprobe"))
        self.assertIn(b"fcntlprobe: 0 BAD", self.guest("fcntlprobe"))
        self.assertIn(b"aioprobe: 58 checks, 0 failed", self.guest("aioprobe"))

    def test_clocks(self):
        output = self.guest("clockprobe", "0.5", "20")
        self.assertNotIn(b"BACK", output)
        self.assertNotIn(b"EARLY", output)
        self.assertEqual(output.count(b"waits, early by at most 0.000"), 22)
        timers = self.guest("timerprobe")
        self.assertNotIn(b"never fired", timers)
        self.assertEqual(timers.count(b"(want 0.300)"), 10)

    def test_message_ownership(self):
        late = self.guest("machlate")
        self.assertRegex(late, rb"machlate: ok \(50 late events checked\)")
        for mode in ("knote", "own"):
            with self.subTest(mode=mode):
                messages = self.guest("machdup", "1", "4", mode, "64")
                self.assertIn(b"machdup: ok", messages)
                self.assertIn(b"0 twice, 0 lost, 0 sends refused", messages)

    def test_filesystem(self):
        for name, count in (("rootvol", 15), ("setattrprobe", 4)):
            with self.subTest(name=name):
                output = self.guest(name)
                self.assertNotIn(b"BAD", output)
                self.assertEqual(output.count(b"ok  "), count)

    def test_cache_path(self):
        from guest.cache import cache_fixture
        # This probe checks image headers and never calls Objective-C.
        with tempfile.TemporaryDirectory() as directory:
            cache, _ = cache_fixture(directory)
            name = "/usr/lib/libobjc.A.dylib"
            raw = bytearray(cache.read_bytes())
            struct.pack_into("<I", raw, 640 + 24, 850)
            struct.pack_into("32s", raw, 850, name.encode())
            cache.write_bytes(raw)
            out = self.guest("cachepath", settings={"BLOODX86SIM_DYLD_CACHE": str(cache),
                                                     "BLOODX86SIM_LOAD_DYLIB": name})
        self.assertIn(b"path " + os.fsencode(cache), out)
        self.assertIn(b"uuid 01010101-0101-0101-0101-010101010101", out)
        self.assertIn(b"range 0x180000000 + 0x18000", out)
        self.assertTrue(out.endswith(b"cachepath: ok\n"))

    def test_raw_svc(self):
        from guest.cache import cache_fixture
        # The guest explicitly checks for a mapped dyld cache. Build one
        # locally with the same split-file/UUID layout as the loader tests.
        with tempfile.TemporaryDirectory() as directory:
            cache, _ = cache_fixture(directory)
            output = self.guest("rawsvc", settings={"BLOODX86SIM_DYLD_CACHE": str(cache)})
        self.assertIn(b"raw mach_msg2 thread_get_state: kr 0 count 68", output)
        self.assertIn(b"mach_msg thread_get_state: kr 0 count 68", output)
        self.assertIn(b"indirect shared_region_check_np: x0 0 carry 0 start 0x180000000", output)
        self.assertTrue(output.endswith(b"0 BAD\n"))


def benchmark():
    # These are the integer results and FP checksums of the *same Mach-O*
    # on ARM. Compiler flags and contraction can change the floating sums
    # if a reference is instead built from a different source revision.
    expected = {
        "int": 12841543376875999894, "calls": 2178309, "indirect": 7866224192619417946,
        "memcpy": 231, "copyloop": 24, "sort": 1073460870,
        "fp": 21959262, "simd": 448626,
    }
    result = Upstream().guest("bench", "1", timeout=240)
    print(result.decode(), end="")
    rows = re.findall(rb"^(\w+) +best +[^\n]+? +result +(\d+) *$", result, re.M)
    if len(rows) != len(expected) or {k.decode(): int(v) for k, v in rows} != expected:
        raise SystemExit("bench.sim produced missing or incorrect results")


if __name__ == "__main__":
    if not (GUEST / "hello.sim").is_file():
        raise SystemExit("Set BX_APP to the x86Sim installation containing tests/arm64")
    if sys.argv[1:] == ["--bench"]:
        benchmark()
    else:
        unittest.main(verbosity=2)
