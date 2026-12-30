"""Build and run ARM64 app and test bundles using the public CLI."""
from pathlib import Path
import fcntl
import json
import os
import plistlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CLI = ROOT / "target/bloodx86sim"
LIB = ROOT / "target/guest"
EXAMPLE = ROOT / "examples/Tide"
SOURCE = ROOT / "tests/guest/bundle.m"


LLVM = all(shutil.which(tool) for tool in ("llvm-profdata", "llvm-cov"))


class AppBuild(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="app build ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.app = self.root / "Sample.app"
        self.data = self.root / "Assets"
        (self.data / "Tests/Nested").mkdir(parents=True)
        (self.data / "Tests/Nested/data.txt").write_bytes(b"hello")
        (self.data / "Base.lproj").mkdir()
        (self.data / "Base.lproj/Localizable.strings").write_bytes(
            plistlib.dumps({"test": "你好"}, fmt=plistlib.FMT_BINARY))

    def command(self, *args, status=0):
        res = subprocess.run([CLI, *args], capture_output=True, timeout=20, cwd=self.root)
        self.assertEqual(res.returncode, status, (args, res.stderr[-1000:]))
        self.assertNotIn(b"Traceback", res.stderr)
        return res

    def build(self, *args, status=0):
        return self.command("app", "build", "-o", self.app, "--bundle-identifier", "org.example.Sample",
                            "--resources", self.data, SOURCE, *args, status=status)

    def launch(self, *args, status=0):
        return self.command("exec", "--library-path", LIB, *args, "--app", self.app, status=status)

    def test_build_and_read_resources(self):
        result = json.loads(self.build().stdout)
        self.assertEqual(result["identifier"], "org.example.Sample")
        (self.app / "sibling").write_bytes(b"private")
        original = self.app / "Resources/Tests/Nested/data.txt"
        info = self.app / "Info.plist"
        self.launch()
        info.write_bytes(plistlib.dumps(plistlib.loads(info.read_bytes())))
        self.launch()
        self.assertEqual(original.read_bytes(), b"hello")
        self.assertFalse((self.app / "Resources/new").exists())
        self.assertIn(b"already exists", self.build(status=2).stderr)
        self.launch("--profile", original, status=126)
        self.assertEqual(original.read_bytes(), b"hello")

    def test_persistent_storage(self):
        self.command("app", "build", "-o", self.app, ROOT / "tests/guest/persistence.m")
        data = self.root / "App data"
        path = data / "org.bloodx86sim.Sample" / "Application.bxdata"

        def run(action, *options, status=0):
            return self.command("exec", "--library-path", LIB, *options, "--data-dir", data,
                                "--app", self.app, action, status=status)

        run("write")
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        saved = path.read_bytes()
        self.assertGreater(len(saved), 65536)
        self.assertNotIn(b"not persistent", saved)
        self.assertNotIn(b"/var/mobile/Library/Caches/", saved)
        self.assertNotIn(b"/tmp/new.txt", saved)
        run("read")
        self.command("exec", "--library-path", LIB, "--app", self.app, "new")
        run("fail", status=89)
        self.assertEqual(path.read_bytes(), saved)
        run("read")
        # Same directory, same binary, different application domain.
        meta = self.app / "Info.plist"
        cfg = plistlib.loads(meta.read_bytes())
        old = cfg["CFBundleIdentifier"]
        cfg["CFBundleIdentifier"] = "org.example.Other"
        meta.write_bytes(plistlib.dumps(cfg))
        run("new")
        self.assertTrue((data / "org.example.Other" / path.name).exists())
        cfg["CFBundleIdentifier"] = old
        meta.write_bytes(plistlib.dumps(cfg))
        run("delete")
        run("new")
        self.assertLess(path.stat().st_size, 2048)
        self.assertEqual(list(path.parent.iterdir()), [path])

    def test_storage_refuses_unsafe_or_corrupt_files(self):
        self.command("app", "build", "-o", self.app, ROOT / "tests/guest/persistence.m")
        data = self.root / "App data"
        path = data / "org.bloodx86sim.Sample" / "Application.bxdata"
        self.command("exec", "--library-path", LIB, "--data-dir", data, "--app", self.app, "write")
        saved = path.read_bytes()
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            fcntl.flock(directory, fcntl.LOCK_EX)
            result = self.launch("--data-dir", data, status=126)
            self.assertIn(b"busy", result.stderr)
        finally:
            os.close(directory)
        self.assertEqual(path.read_bytes(), saved)
        result = self.launch("--profile", path, "--data-dir", data, status=126)
        self.assertIn(b"conflict", result.stderr)
        self.assertEqual(path.read_bytes(), saved)
        for altered in (saved[:17], saved + b"trailing", saved[:1000] + b"!" + saved[1001:],
                        saved.replace(b"/Notebook/", b"/../ebook/", 1)):
            self.assertNotEqual(saved, altered)
            path.write_bytes(altered)
            self.assertIn(b"snapshot", self.launch("--data-dir", data, status=126).stderr)
            self.assertEqual(path.read_bytes(), altered)
        path.write_bytes(saved)
        victim = self.root / "original"
        path.rename(victim)
        path.symlink_to(victim)
        self.launch("--data-dir", data, status=126)
        self.assertTrue(path.is_symlink())
        path.unlink()
        os.link(victim, path)
        self.launch("--data-dir", data, status=126)
        self.assertEqual(victim.read_bytes(), saved)
        self.launch("--data-dir", self.app / "data", status=1)
        self.assertFalse((self.app / "data").exists())
        meta = self.app / "Info.plist"
        cfg = plistlib.loads(meta.read_bytes())
        cfg["CFBundleIdentifier"] = "../outside"
        meta.write_bytes(plistlib.dumps(cfg))
        self.launch("--data-dir", data, status=1)
        self.assertFalse((self.root / "outside").exists())

    def test_hosted_storage(self):
        guest = ROOT / "tests/guest"
        bundle = self.root / "Notes.xctest"
        data = self.root / "App data"
        self.command("app", "build", "-o", self.app, guest / "navigation.m")
        self.command("app", "build", "-o", bundle, guest / "navigation_tests.m")
        self.command("app", "test", bundle, "--host", self.app, "--data-dir", data)
        shared = self.command("app", "tree", self.app, "--data-dir", data, "--press", "open")
        fresh = self.command("app", "tree", self.app, "--press", "open")
        self.assertIn(b"Forest", shared.stdout)
        self.assertIn(b"Blue Lake", fresh.stdout)

    def test_spawn_from_app(self):
        self.command("app", "build", "-o", self.app, ROOT / "tests/guest/spawn_app.c")
        self.assertEqual(self.launch("--children", "1").stdout, b"Ping\n")

    def test_resource_limits(self):
        link = self.data / "alias"
        link.symlink_to(SOURCE)
        self.build(status=2)
        self.assertFalse(self.app.exists())
        link.unlink()
        self.build()
        extra = self.app / "Resources/other"
        extra.symlink_to(SOURCE)
        self.launch(status=126)
        extra.unlink()
        os.mkfifo(extra)
        self.launch(status=126)
        extra.unlink()
        with extra.open("xb") as f:
            f.truncate((32 << 20) + 1)
        self.launch(status=126)
        extra.unlink()
        for n in range(192):
            (self.app / f"Resources/extra{n}").touch()
        self.launch(status=126)

    def test_reject_special_resources(self):
        link = self.root / "linked"
        link.symlink_to(self.data, target_is_directory=True)
        self.command("app", "build", "-o", self.app, "--resources", link, SOURCE, status=2)
        info = self.root / "metadata.plist"
        info.write_bytes(plistlib.dumps({}))
        alias = self.root / "alias.plist"
        alias.symlink_to(info)
        self.build("--info-plist", alias, status=2)
        fifo = self.data / "pipe"
        os.mkfifo(fifo)
        self.build(status=2)
        fifo.unlink()
        big = self.data / "too-large"
        with big.open("xb") as f:
            f.truncate((32 << 20) + 1)
        self.build(status=2)
        self.assertFalse(self.app.exists())
        self.assertFalse(list(self.root.glob(".bx-build-*")))

    def test_invalid_build(self):
        for name in ("../other", "Info.plist", "Resources", "", 1):
            plist = self.root / "Info.plist"
            plist.write_bytes(plistlib.dumps({"CFBundleExecutable": name}))
            self.build("--info-plist", plist, status=2)
        self.command("app", "build", "-o", self.app, "--resources", self.root, SOURCE, status=2)
        bad = self.root / "bad.m"
        bad.write_text("#error invalid build")
        self.command("app", "build", "-o", self.app, bad, status=2)
        self.assertFalse(self.app.exists())
        self.assertFalse(list(self.root.glob(".bx-build-*")))
        self.assertFalse((self.root / "other").exists())

    @unittest.skipUnless(LLVM, "requires LLVM coverage tools")
    def test_instrumented_host_and_bundle(self):
        tests = self.root / "TideTests.xctest"
        self.command("app", "build", "--coverage", "-o", self.app, EXAMPLE / "main.m", EXAMPLE / "Coast.m")
        self.command("app", "build", "--coverage", "-o", tests, EXAMPLE / "TideTests.m")
        report = self.root / "Coverage Results"
        args = ("app", "test", tests, "--host", self.app, "--repeat", "2", "--coverage", report)
        result = self.command(*args, "--minimum-coverage", "1", "--json", "results.json")
        self.assertIn(b"Coverage lines", result.stdout)
        data = json.loads((self.root / "results.json").read_bytes())
        self.assertEqual(data["passed"], 4)
        self.assertEqual(len(data["coverage"]["images"]), 2)
        self.assertEqual(set(f.name for f in report.iterdir()),
                         {"Coverage.profdata", "coverage.json", "lcov.info", "report.txt"})
        for file in ("results.json", report):
            summary = json.loads(self.command("coverage", "summary", file, "--json").stdout)
            self.assertEqual(summary, data["coverage"]["lines"])
        coverage = json.loads((report / "coverage.json").read_bytes())["data"][0]
        self.assertEqual(data["coverage"]["totals"], coverage["totals"])
        self.assertGreater(coverage["totals"]["branches"]["covered"], 0)
        self.assertTrue(any(f["name"] == "main" and f["count"] == 2 for f in coverage["functions"]))
        lcov = (report / "lcov.info").read_text()
        self.assertIn("FNDA:2,main\n", lcov)
        self.assertIn("FNDA:2,TideTests.m:-[TideTests testDuration]", lcov)
        self.command(*args, status=2)
        self.assertEqual(lcov, (report / "lcov.info").read_text())

    @unittest.skipUnless(LLVM, "requires LLVM coverage tools")
    def test_coverage_gate(self):
        tests = self.root / "Gate.xctest"
        src = self.root / "Gate.m"
        src.write_text("""#import <XCTest/XCTest.h>
@interface Gate : XCTestCase @end
@implementation Gate
- (void)testOne { XCTAssertTrue(1); }
- (void)testTwo {
    XCTFail(@"not selected");
}
@end
""")
        self.command("app", "build", "--coverage", "--debug", "-o", tests, src)
        args = ("app", "test", tests, "--json", "-", "--only-testing", "Gate/testOne")
        p = self.command(*args, "--coverage", "out", "--minimum-coverage", "100", status=1)
        data = json.loads(p.stdout)
        self.assertIn(b"below 100%", p.stderr)
        self.assertEqual(data["passed"], 1)
        self.assertLess(data["coverage"]["lines"]["percent"], 100)
        self.assertTrue((self.root / "out" / "lcov.info").is_file())
        p = self.command(*args, "--minimum-coverage", "0")
        self.assertNotIn("directory", json.loads(p.stdout)["coverage"])
        self.command(*args, "--minimum-coverage", "nan", status=2)
        self.command(*args, "--list", "--coverage", "bad", status=2)
        self.command(*args, "--coverage", "-", status=2)
        p = self.command("app", "test", tests, "--only-testing", "Gate/testTwo",
                         "--coverage", "failed", "--json", "-", status=1)
        self.assertEqual(json.loads(p.stdout)["failed"], 1)
        self.assertTrue((self.root / "failed" / "lcov.info").is_file())
        self.assertFalse(list(self.root.glob(".bx-cov-*")))

    def test_hosted_example(self):
        app, tests = self.root / "Tide.app", self.root / "TideTests.xctest"
        self.command("app", "build", "-o", app, "--info-plist", EXAMPLE / "Info.plist",
                     EXAMPLE / "main.m", EXAMPLE / "Coast.m")
        self.command("app", "build", "-o", tests, "--debug", EXAMPLE / "TideTests.m")
        result = self.command("app", "test", tests, "--host", app, "--json", "-")
        self.assertEqual(json.loads(result.stdout)["passed"], 2)
        p = self.command("app", "test", tests, "--host", app, "--coverage", "out", status=2)
        self.assertIn(b"no coverage counters", p.stderr)
        self.assertFalse((self.root / "out").exists())
        self.command("app", "capture", app, "--format", "bgra", "-o", "frame.bgra")
        self.assertEqual((self.root / "frame.bgra").stat().st_size, 390*844*4)


if __name__ == "__main__":
    unittest.main()
