"""Exercise an extracted distribution without paths into the source tree."""
import hashlib
import json
import os
import shutil
from pathlib import Path
import subprocess
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
NAME = "bloodx86sim-linux-x86_64"


class Package(unittest.TestCase):
    def test_out_of_tree(self):
        tmp = tempfile.TemporaryDirectory(prefix="package with spaces ")
        self.addCleanup(tmp.cleanup)
        base = Path(tmp.name)
        root = base / NAME
        with tarfile.open(ROOT / "target" / (NAME + ".tar.gz")) as archive:
            names = set()
            for entry in archive:
                parts = Path(entry.name).parts
                self.assertEqual(parts[0], NAME)
                self.assertNotIn("..", parts)
                self.assertTrue(entry.isfile() and entry.name not in names)
                names.add(entry.name)
                archive.extract(entry, base, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))
        manifest = (root / "SHA256SUMS").read_text().splitlines()
        self.assertEqual(len(manifest), len(names) - 1)
        for row in manifest:
            expected, file = row.split("  ")
            self.assertEqual(hashlib.sha256((root/file).read_bytes()).hexdigest(), expected, file)
        env = {k: os.environ[k] for k in ("PATH", "LANG", "LD_LIBRARY_PATH") if k in os.environ}
        env.update(HOME=str(base), PYTHONDONTWRITEBYTECODE="1")

        def cli(*args):
            proc = subprocess.run([root / "target/bloodx86sim", *args], cwd=base, env=env,
                                  timeout=25, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stderr[-1000:])
            return proc.stdout

        app = root / "target/Tide.app"
        tests = root / "target/TideTests.xctest"
        picture = base / "tide.png"
        cli("app", "capture", app, "--press", "break", "-o", picture)
        self.assertTrue(picture.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"))
        report = json.loads(cli("app", "test", tests, "--host", app, "--json", "-"))
        self.assertEqual(report["passed"], 2)
        src = root / "examples/Tide"
        cli("app", "build", "-o", "New.app", src / "main.m", src / "Coast.m")
        cli("app", "build", "-o", "New.xctest", src / "TideTests.m")
        cli("app", "capture", "New.app", "--press", "break", "-o", "new.png")
        self.assertEqual((base / "new.png").read_bytes(), picture.read_bytes())
        cli("app", "test", "New.xctest", "--host", "New.app", "--junit", "results.xml")
        self.assertTrue((base / "results.xml").is_file())
        fixtures = root / "tests/guest"
        cli("app", "build", "-o", "Controls.app", fixtures / "controls.m")
        coverage = all(shutil.which(tool) for tool in ("llvm-profdata", "llvm-cov"))
        cli("app", "build", "-o", "Controls.xctest", fixtures / "controls_tests.m",
            *(["--coverage"] if coverage else []))
        report = json.loads(cli("app", "test", "Controls.xctest", "--host", "Controls.app", "--json", "-"))
        self.assertEqual(report["passed"], 1)
        if coverage:
            cli("app", "test", "Controls.xctest", "--host", "Controls.app", "--coverage", "cov")
            self.assertIn("controls_tests.m", (base / "cov/lcov.info").read_text())
        cli("app", "build", "-o", "Notes.app", fixtures / "persistence.m")
        for action in ("write", "read"):
            cli("exec", "--library-path", root / "target/guest", "--data-dir", "Notes data",
                "--app", "Notes.app", action)
        cli("app", "build", "-o", "Spawn.app", fixtures / "spawn_app.c")
        data = cli("exec", "--children", "1", "--library-path", root / "target/guest", "--app", "Spawn.app")
        self.assertEqual(data, b"Ping\n")


if __name__ == "__main__":
    unittest.main()
