"""Exercise the opt-in standalone CPU sampler and CLI argument handling."""
import json
from pathlib import Path
import shutil
import tempfile
import unittest

from standalone import CLI, HOST, link, system_guest, run


@unittest.skipUnless(shutil.which("ld64.lld"), "requires LLVM Darwin linker")
class Profiler(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.tmp = Path(d.name)
        self.out = self.tmp / "stats.speedscope.json"

    def capture(self, image, *args):
        result = run(CLI, "exec", "--stats", "--profiler", self.out, "--sample-us", "10",
                     "--compilers", "1", "--", image, *args)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertGreater(json.loads(result.stderr)["instructions"], 0)
        self.assertEqual(self.out.stat().st_mode & 0o777, 0o600)
        data = json.loads(self.out.read_text())
        frames = data["shared"]["frames"]
        self.assertTrue(data["$schema"].endswith("/file-format-schema.json"))
        self.assertTrue(any(Path(f.get("file", "")) == image for f in frames))
        for thread in data["profiles"]:
            self.assertEqual(thread["type"], "sampled")
            self.assertEqual(thread["unit"], "nanoseconds")
            self.assertEqual(len(thread["weights"]), len(thread["samples"]))
            self.assertGreater(thread["endValue"], 0)
            self.assertEqual(sum(thread["weights"]), thread["endValue"])
            for sample in thread["samples"]:
                self.assertTrue(1 <= len(sample) <= 32)
                self.assertTrue(all(0 <= index < len(frames) for index in sample))
        return data["profiles"], frames

    def test_stack_and_escaped_paths(self):
        image = link(self.tmp, '文件 "cpu"', """
            stp x29, x30, [sp, #-16]!
            mov x29, sp
            bl _spin
            ldp x29, x30, [sp], #16
            ret
        _spin:
            stp x29, x30, [sp, #-16]!
            mov x29, sp
            mov x0, #40
            lsl x0, x0, #16
        Lrepeat:
            subs x0, x0, #1
            b.ne Lrepeat
            ldp x29, x30, [sp], #16
            ret
        """)
        threads, frames = self.capture(image, "--gdb", "--stats")
        self.assertEqual(len(threads), 1)
        self.assertTrue(any(len(row) > 1 and "_spin" in frames[row[-1]]["name"]
                            and "_main" in frames[row[-2]]["name"]
                            for row in threads[0]["samples"]), frames)

    def test_distinct_threads(self):
        source = self.tmp / "sample.c"
        source.write_text("""
            typedef unsigned long id;
            extern int pthread_create(id *, const void *, void *(*)(void *), void *);
            extern int pthread_join(id, void **);
            void *worker(void *p) {
                for (volatile int n=0; n<10000; ++n) {}
                return p;
            }
            int main(void) {
                id a, b;
                if (pthread_create(&a, 0, worker, 0) || pthread_join(a, 0)) return 1;
                if (pthread_create(&b, 0, worker, 0) || pthread_join(b, 0)) return 2;
                return 0;
            }
        """)
        image = system_guest(self.tmp, source, ["pthread_create", "pthread_join"])
        threads, _ = self.capture(image)
        names = {t["name"] for t in threads}
        self.assertEqual(len(names), 3)
        self.assertIn("guest thread 1", names)

    def test_readonly_and_path_collisions(self):
        image = link(self.tmp, "ok", "mov x0,#0\nret")
        before = image.read_bytes()
        self.assertEqual(run(HOST, "--profiler", image, image).returncode, 126)
        self.assertEqual(image.read_bytes(), before)
        linkname = self.tmp / "alias"
        linkname.symlink_to(image)
        self.assertEqual(run(HOST, "--profiler", linkname, image).returncode, 126)
        self.assertEqual(run(HOST, "--profiler", self.out, "--profile", self.out, image).returncode, 126)
        self.assertFalse(self.out.exists())
        self.assertEqual(run(HOST, "--profiler", self.out, "--sample-us", "0", image).returncode, 126)
        self.assertFalse(self.out.exists())
        self.assertEqual(run(HOST, "--gdb").returncode, 2)
        self.assertEqual(run(HOST, "--unknown").returncode, 2)
        self.assertIn(b"--profiler", run(CLI, "exec", "--help", check=True).stdout)


if __name__ == "__main__":
    unittest.main()
